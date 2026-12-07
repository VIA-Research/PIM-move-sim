#ifndef __MEMORY_H
#define __MEMORY_H

#include "Config.h"
#include "DRAM.h"
#include "Request.h"
#include "Controller.h"
#include "Statistics.h"
#include <vector>
#include <unordered_map>
#include <functional>
#include <cmath>
#include <cassert>
#include <tuple>
#include <stdint.h> // NOTE(dongjae.lee@kaist.ac.kr)

using namespace std;

typedef vector<unsigned int> MapSrcVector;
typedef map<unsigned int, MapSrcVector > MapSchemeEntry;
typedef map<unsigned int, MapSchemeEntry> MapScheme;

namespace ramulator
{

class MemoryBase{
public:
    MemoryBase() {}
    virtual ~MemoryBase() {}
    virtual double clk_ns() = 0;
    virtual void tick() = 0;
    virtual bool send(const Request& req) = 0;
    virtual int pending_requests() = 0;
    virtual void finish(void) = 0;
    virtual long page_allocator(long addr, int coreid) = 0;
    virtual void record_core(int coreid) = 0;
    virtual void set_high_writeq_watermark(const float watermark) = 0;
    virtual void set_low_writeq_watermark(const float watermark) = 0;
};

template <class T, template<typename> class Controller = Controller >
class Memory : public MemoryBase
{
protected:
  ScalarStat dram_capacity;
  ScalarStat num_dram_cycles;
  ScalarStat num_incoming_requests;
  VectorStat num_read_requests;
  VectorStat num_write_requests;
  ScalarStat ramulator_active_cycles;
  VectorStat incoming_requests_per_channel;
  VectorStat incoming_read_reqs_per_channel;

  ScalarStat physical_page_replacement;
  ScalarStat maximum_bandwidth;
  ScalarStat in_queue_req_num_sum;
  ScalarStat in_queue_read_req_num_sum;
  ScalarStat in_queue_write_req_num_sum;
  ScalarStat in_queue_req_num_avg;
  ScalarStat in_queue_read_req_num_avg;
  ScalarStat in_queue_write_req_num_avg;

#ifndef INTEGRATED_WITH_GEM5
  VectorStat record_read_requests;
  VectorStat record_write_requests;
#endif

  long max_address;
  MapScheme mapping_scheme;
  // Host execution optimization only: this is not a modeled hardware cache.
  // A full controller queue retries the same immutable address mapping many times.
  std::unordered_map<uint64_t, std::vector<int>> mapping_memo;
  
public:
    enum class Type {
        ChRaBaRoCo,
        RoBaRaCoCh,
        MAX,
    } type = Type::ChRaBaRoCo; //NOTE(dongjae.lee@kaist.ac.kr): Mapping for PIM

    enum class Translation {
      None,
      Random,
      MAX,
    } translation = Translation::None;

    std::map<string, Translation> name_to_translation = {
      {"None", Translation::None},
      {"Random", Translation::Random},
    };

    vector<int> free_physical_pages;
    long free_physical_pages_remaining;
    map<pair<int, long>, long> page_translation;

    vector<Controller<T>*> ctrls;
    T * spec;
    vector<int> addr_bits;
    string mapping_file;
    bool use_mapping_file;
    bool dump_mapping;

    //NOTE(dongjae.lee@kaist.ac.kr): Only for debugging purpose
    std::string standard;
    
    int tx_bits;

    Memory(const Config& configs, vector<Controller<T>*> ctrls)
        : ctrls(ctrls),
          spec(ctrls[0]->channel->spec),
          addr_bits(int(T::Level::MAX))
    {
        assert(configs.get_core_num() > 0);

        // make sure 2^N channels/ranks
        // TODO support channel number that is not powers of 2
        //TODO(dongjae.lee@kaist.ac.kr): Need to fix this part to implement 3 channels (3-way interleaving)
        int *sz = spec->org_entry.count;
        assert((sz[0] & (sz[0] - 1)) == 0);
        assert((sz[1] & (sz[1] - 1)) == 0);
        // validate size of one transaction
        int tx = (spec->prefetch_size * spec->channel_width / 8);
        tx_bits = calc_log2(tx);
        assert((1<<tx_bits) == tx);

        standard = configs["standard"];
        
        // Parsing mapping file and initialize mapping table
        use_mapping_file = false;
        dump_mapping = false;
        //NOTE(dongjae.lee@kaist.ac.kr): DDR4 enabled for custom mapping
        if (spec->standard_name.substr(0, 4) == "DDR3" || spec->standard_name.substr(0, 4) == "DDR4") {
            if (configs["mapping"] != "defaultmapping"){
                dump_mapping = true;
                init_mapping_with_file(configs["mapping"]);
              
                use_mapping_file = true;
            }
        }
        // If hi address bits will not be assigned to Rows
        // then the chips must not be LPDDRx 6Gb, 12Gb etc.
        if (type != Type::RoBaRaCoCh && spec->standard_name.substr(0, 5) == "LPDDR")
            assert((sz[int(T::Level::Row)] & (sz[int(T::Level::Row)] - 1)) == 0);

        max_address = spec->channel_width / 8;

        for (unsigned int lev = 0; lev < addr_bits.size(); lev++) {
            addr_bits[lev] = calc_log2(sz[lev]);
            max_address *= sz[lev];
        }

        addr_bits[int(T::Level::MAX) - 1] -= calc_log2(spec->prefetch_size);

        // Initiating translation
        if (configs.contains("translation")) {
            translation = name_to_translation[configs["translation"]];
        }
        if (translation != Translation::None) {
            // construct a list of available pages
            // TODO: this should not assume a 4KB page!
            free_physical_pages_remaining = max_address >> 12;

            free_physical_pages.resize(free_physical_pages_remaining, -1);
        }

        if (standard == "UPMEM_PIM") {
            init_profile_bw(configs.get_channels());
        }

        dram_capacity
            .name("dram_capacity")
            .desc("Number of bytes in simulated DRAM")
            .precision(0)
            ;
        dram_capacity = max_address;

        num_dram_cycles
            .name("dram_cycles")
            .desc("Number of DRAM cycles simulated")
            .precision(0)
            ;
        num_incoming_requests
            .name("incoming_requests")
            .desc("Number of incoming requests to DRAM")
            .precision(0)
            ;
        num_read_requests
            .init(configs.get_core_num())
            .name("read_requests")
            .desc("Number of incoming read requests to DRAM per core")
            .precision(0)
            ;
        num_write_requests
            .init(configs.get_core_num())
            .name("write_requests")
            .desc("Number of incoming write requests to DRAM per core")
            .precision(0)
            ;
        incoming_requests_per_channel
            .init(sz[int(T::Level::Channel)])
            .name("incoming_requests_per_channel")
            .desc("Number of incoming requests to each DRAM channel")
            ;
        incoming_read_reqs_per_channel
            .init(sz[int(T::Level::Channel)])
            .name("incoming_read_reqs_per_channel")
            .desc("Number of incoming read requests to each DRAM channel")
            ;

        ramulator_active_cycles
            .name("ramulator_active_cycles")
            .desc("The total number of cycles that the DRAM part is active (serving R/W)")
            .precision(0)
            ;
        physical_page_replacement
            .name("physical_page_replacement")
            .desc("The number of times that physical page replacement happens.")
            .precision(0)
            ;
        maximum_bandwidth
            .name("maximum_bandwidth")
            .desc("The theoretical maximum bandwidth (Bps)")
            .precision(0)
            ;
        in_queue_req_num_sum
            .name("in_queue_req_num_sum")
            .desc("Sum of read/write queue length")
            .precision(0)
            ;
        in_queue_read_req_num_sum
            .name("in_queue_read_req_num_sum")
            .desc("Sum of read queue length")
            .precision(0)
            ;
        in_queue_write_req_num_sum
            .name("in_queue_write_req_num_sum")
            .desc("Sum of write queue length")
            .precision(0)
            ;
        in_queue_req_num_avg
            .name("in_queue_req_num_avg")
            .desc("Average of read/write queue length per memory cycle")
            .precision(6)
            ;
        in_queue_read_req_num_avg
            .name("in_queue_read_req_num_avg")
            .desc("Average of read queue length per memory cycle")
            .precision(6)
            ;
        in_queue_write_req_num_avg
            .name("in_queue_write_req_num_avg")
            .desc("Average of write queue length per memory cycle")
            .precision(6)
            ;
#ifndef INTEGRATED_WITH_GEM5
        record_read_requests
            .init(configs.get_core_num())
            .name("record_read_requests")
            .desc("record read requests for this core when it reaches request limit or to the end")
            ;

        record_write_requests
            .init(configs.get_core_num())
            .name("record_write_requests")
            .desc("record write requests for this core when it reaches request limit or to the end")
            ;
#endif

    }

    ~Memory()
    {
        for (auto ctrl: ctrls)
            delete ctrl;
        delete spec;
    }

    double clk_ns()
    {
        return spec->speed_entry.tCK;
    }

    void record_core(int coreid) {
#ifndef INTEGRATED_WITH_GEM5
      record_read_requests[coreid] = num_read_requests[coreid];
      record_write_requests[coreid] = num_write_requests[coreid];
#endif
      for (auto ctrl : ctrls) {
        ctrl->record_core(coreid);
      }
    }

    void tick()
    {
        ++num_dram_cycles;
        int cur_que_req_num = 0;
        int cur_que_readreq_num = 0;
        int cur_que_writereq_num = 0;
        for (auto ctrl : ctrls) {
          cur_que_req_num += ctrl->readq.size() + ctrl->writeq.size() + ctrl->pending.size();
          cur_que_readreq_num += ctrl->readq.size() + ctrl->pending.size();
          cur_que_writereq_num += ctrl->writeq.size();
        }
        in_queue_req_num_sum += cur_que_req_num;
        in_queue_read_req_num_sum += cur_que_readreq_num;
        in_queue_write_req_num_sum += cur_que_writereq_num;

        bool is_active = false;
        for (auto ctrl : ctrls) {
          is_active = is_active || ctrl->is_active();
          ctrl->tick();
        }
        if (is_active) {
          ramulator_active_cycles++;
        }

        if (standard == "UPMEM_PIM") {
            print_profile_bw();
        }
    }

    bool send(const Request& original)
    {
        //TODO(dongjae.lee@kaist.ac.kr): Sanity check
        //PA address range must be checked. Current system does not check the address range

        vector<int> coords(addr_bits.size());
        long addr = original.addr;
        int coreid = original.coreid;

        // Each transaction size is 2^tx_bits, so first clear the lowest tx_bits bits
        clear_lower_bits(addr, tx_bits);

        if (use_mapping_file) {
            apply_mapping((uint64_t)addr, coords);
        }
        else {
            switch(int(type)){
                case int(Type::ChRaBaRoCo):
                    for (int i = addr_bits.size() - 1; i >= 0; i--)
                        coords[i] = slice_lower_bits(addr, addr_bits[i]);
                    break;
                case int(Type::RoBaRaCoCh):
                    coords[0] = slice_lower_bits(addr, addr_bits[0]);
                    coords[addr_bits.size() - 1] = slice_lower_bits(addr, addr_bits[addr_bits.size() - 1]);
                    for (int i = 1; i <= int(T::Level::Row); i++)
                        coords[i] = slice_lower_bits(addr, addr_bits[i]);
                    break;
                default:
                    assert(false);
            }
        }

        // A rejected enqueue has no side effects. Avoid copying callback objects
        // for failed retries; keep the same queue test, attempt order, and cycles.
        auto request_type = original.type;
        if (!ctrls[coords[0]]->can_enqueue(request_type)) return false;
        Request req(original);
        req.addr_vec = std::move(coords);
        if(ctrls[req.addr_vec[0]]->enqueue(req)) {
            // tally stats here to avoid double counting for requests that aren't enqueued

            if (standard == "UPMEM_PIM") {
                collect_profile_bw(req.addr_vec[0]);
            }

            ++num_incoming_requests;
            if (req.type == Request::Type::READ) {
              ++num_read_requests[coreid];
              ++incoming_read_reqs_per_channel[req.addr_vec[int(T::Level::Channel)]];
            }
            if (req.type == Request::Type::WRITE) {
              ++num_write_requests[coreid];
            }
            ++incoming_requests_per_channel[req.addr_vec[int(T::Level::Channel)]];
            return true;
        }

        return false;
    }


    //NOTE(dongjae.lee@kaist.ac.kr): Custom function
    bool can_push(long &req_addr, Request::Type& req_type)
    {
        vector<int> addr_vect;
        addr_vect.resize(addr_bits.size());

        clear_lower_bits(req_addr, tx_bits);

        if (use_mapping_file) {
            apply_mapping((uint64_t)req_addr, addr_vect);
        }
        else {
            switch(int(type)) {
                case int(Type::ChRaBaRoCo):
                    for (int i = addr_bits.size() - 1; i >= 0; i--)
                        addr_vect[i] = slice_lower_bits(req_addr, addr_bits[i]);
                    break;
                case int(Type::RoBaRaCoCh):
                    addr_vect[0] = slice_lower_bits(req_addr, addr_bits[0]);
                    addr_vect[addr_bits.size() - 1] = slice_lower_bits(req_addr, addr_bits[addr_bits.size() - 1]);
                    for (int i = 1; i <= int(T::Level::Row); i++)
                        addr_vect[i] = slice_lower_bits(req_addr, addr_bits[i]);
                    break;
                default:
                    assert(false);
            }
        }

        return ctrls[addr_vect[0]]->can_enqueue(req_type);
    }


    void init_mapping_with_file(string filename){
        mapping_memo.clear();
        ifstream file(filename);
        assert(file.good() && "Bad mapping file");
        // possible line types are:
        // 0. Empty line
        // 1. Direct bit assignment   : component N   = x
        // 2. Direct range assignment : component N:M = x:y
        // 3. XOR bit assignment      : component N   = x y z ...
        // 4. Comment line            : # comment here
        string line;
        char delim[] = " \t";
        while (getline(file, line)) {
            short capture_flags = 0;
            int level = -1;
            int target_bit = -1, target_bit2 = -1;
            int source_bit = -1, source_bit2 = -1;
            // cout << "Processing: " << line << endl;
            bool is_range = false;
            while (true) { // process next word
                size_t start = line.find_first_not_of(delim);
                if (start == string::npos) // no more words
                    break;
                size_t end = line.find_first_of(delim, start);
                string word = line.substr(start, end - start);
                
                if (word.at(0) == '#')// starting a comment
                    break;
                
                size_t col_index;
                int source_min, target_min, target_max;
                switch (capture_flags){
                    case 0: // capturing the component name
                        // fetch component level from channel spec
                        for (int i = 0; i < int(T::Level::MAX); i++)
                            if (word.find(T::level_str[i]) != string::npos) {
                                level = i;
                                capture_flags ++;
                            }
                        break;

                    case 1: // capturing target bit(s)
                        col_index = word.find(":");
                        if ( col_index != string::npos ){
                            target_bit2 = stoi(word.substr(col_index+1));
                            word = word.substr(0,col_index);
                            is_range = true;
                        }
                        target_bit = stoi(word);
                        capture_flags ++;
                        break;

                    case 2: //this should be the delimiter
                        assert(word.find("=") != string::npos);
                        capture_flags ++;
                        break;

                    case 3:
                        if (is_range){
                            col_index = word.find(":");
                            source_bit  = stoi(word.substr(0,col_index));
                            source_bit2 = stoi(word.substr(col_index+1));
                            assert(source_bit2 - source_bit == target_bit2 - target_bit);
                            source_min = min(source_bit, source_bit2);
                            target_min = min(target_bit, target_bit2);
                            target_max = max(target_bit, target_bit2);
                            while (target_min <= target_max){
                                mapping_scheme[level][target_min].push_back(source_min);
                                // cout << target_min << " <- " << source_min << endl;
                                source_min ++;
                                target_min ++;
                            }
                        }
                        else {
                            source_bit = stoi(word);
                            mapping_scheme[level][target_bit].push_back(source_bit);
                        }
                }
                if (end == string::npos) { // this is the last word
                    break;
                }
                line = line.substr(end);
            }
        }
        //NOTE(dongjae.lee@kaist.ac.kr): Too verbose
        // if (dump_mapping)
        //     dump_mapping_scheme();
    }
    
    void dump_mapping_scheme(){
        cout << "Mapping Scheme: " << endl;
        for (MapScheme::iterator map_iter = mapping_scheme.begin(); map_iter != mapping_scheme.end(); map_iter++) //NOTE(dongjae.lee@kaist.ac.kr): LEVEL
        {
            int level = map_iter->first;
            for (MapSchemeEntry::iterator entry_iter = map_iter->second.begin(); entry_iter != map_iter->second.end(); entry_iter++){
                cout << T::level_str[level] << "[" << entry_iter->first << "] := ";
                cout << "PhysicalAddress[" << *(entry_iter->second.begin()) << "]";
                //entry_iter->second.erase(entry_iter->second.begin());
                for (MapSrcVector::iterator it = entry_iter->second.begin() ; it != entry_iter->second.end(); it ++) {
                    if (it == entry_iter->second.begin()) { continue; }
                    cout << " xor PhysicalAddress[" << *it << "]";
                }
                cout << endl;
            }
        }
    }

    //NOTE(dongjae.lee@kaist.ac.kr): new apply_mapping() that is compatible with complex Intel memory mapping scheme
    //TODO(dongjae.lee@kaist.ac.kr): Need to fix this part to implement memory mapping (3-way interleaving)
    void apply_mapping(uint64_t physical_addr, std::vector<int>& addr_vec) {
        const auto memo = mapping_memo.find(physical_addr);
        if (memo != mapping_memo.end()) {
            addr_vec = memo->second;
            return;
        }
        //NOTE(dongjae.lee@kaist.ac.kr): Sanity check
        for (const auto & map_entry : mapping_scheme) {
            int level = map_entry.first;
            
            if (level == int(T::Level::Column)) {
                assert(addr_bits[level] == (int)map_entry.second.size() - calc_log2(spec->prefetch_size));
            } else {
                assert(addr_bits[level] == (int)map_entry.second.size());
            }
        }

        for (const auto & map_entry : mapping_scheme) { //Step1: DRAM/PIM hierarchy (Ch, Rk, Bg, Bk, Row, Col)
            int level = map_entry.first;
            uint64_t dram_addr = (uint64_t)0;

            for (const auto & map_vector : map_entry.second) { //Step2: # of bits for mapping (e.g., 4 chan -> 2bits)
                uint64_t xor_bit = 0;
                for (const auto & map_bit : map_vector.second) { //Step3: # of PA bits used for mapping
                    // DD4: tx_bits = calc_log2(spec->prefetch_size * spec->channel_width / 8) = 6
                    if (map_bit < static_cast<unsigned int>(tx_bits))
                        continue;
                    
                    //(map_bit - tx_bits) due to clear_lower_bits(physical_addr, tx_bits) called before apply_mapping()
                    xor_bit = xor_bit ^ (uint64_t)get_bit_at(physical_addr, (uint64_t)(map_bit - tx_bits));
                }

                assert(map_vector.first >= 0);
                if (level == int(T::Level::Column) && (map_vector.first < calc_log2(spec->prefetch_size))) {
                    dram_addr += (uint64_t)0 << (uint64_t)(map_vector.first);
                } else {
                    dram_addr += xor_bit << (uint64_t)(map_vector.first);
                }
            }
            assert((int)dram_addr >= 0);
            addr_vec[level] = (int)dram_addr;
        }
        if (mapping_memo.size() >= 4096) mapping_memo.clear();
        mapping_memo.emplace(physical_addr, addr_vec);
    }

    long read_count() const { return static_cast<long>(num_read_requests.total()); }
    long write_count() const { return static_cast<long>(num_write_requests.total()); }
    long cycle_count() const { return static_cast<long>(num_dram_cycles.value()); }

    int pending_requests() {
        int reqs = 0;
        for (auto ctrl: ctrls)
            reqs += ctrl->readq.size() + ctrl->writeq.size() + ctrl->otherq.size() + ctrl->actq.size() + ctrl->pending.size();
        return reqs;
    }

    void set_high_writeq_watermark(const float watermark) {
        for (auto ctrl: ctrls)
            ctrl->set_high_writeq_watermark(watermark);
    }

    void set_low_writeq_watermark(const float watermark) {
    for (auto ctrl: ctrls)
        ctrl->set_low_writeq_watermark(watermark);
    }

    void finish(void) {
      dram_capacity = max_address;
      int *sz = spec->org_entry.count;
      maximum_bandwidth = spec->speed_entry.rate * 1e6 * spec->channel_width * sz[int(T::Level::Channel)] / 8;
      long dram_cycles = num_dram_cycles.value();
      for (auto ctrl : ctrls) {
        long read_req = long(incoming_read_reqs_per_channel[ctrl->channel->id].value());
        ctrl->finish(read_req, dram_cycles);
      }

      // finalize average queueing requests
      in_queue_req_num_avg = in_queue_req_num_sum.value() / dram_cycles;
      in_queue_read_req_num_avg = in_queue_read_req_num_sum.value() / dram_cycles;
      in_queue_write_req_num_avg = in_queue_write_req_num_sum.value() / dram_cycles;
    }

    long page_allocator(long addr, int coreid) {
        long virtual_page_number = addr >> 12;

        switch(int(translation)) {
            case int(Translation::None): {
              return addr;
            }
            case int(Translation::Random): {
                auto target = make_pair(coreid, virtual_page_number);
                if(page_translation.find(target) == page_translation.end()) {
                    // page doesn't exist, so assign a new page
                    // make sure there are physical pages left to be assigned

                    // if physical page doesn't remain, replace a previous assigned
                    // physical page.
                    if (!free_physical_pages_remaining) {
                        physical_page_replacement++;
                        long phys_page_to_read = lrand() % free_physical_pages.size();
                        assert(free_physical_pages[phys_page_to_read] != -1);
                        page_translation[target] = phys_page_to_read;
                    } else {
                        // assign a new page
                        long phys_page_to_read = lrand() % free_physical_pages.size();
                        // if the randomly-selected page was already assigned
                        if(free_physical_pages[phys_page_to_read] != -1) {
                            long starting_page_of_search = phys_page_to_read;

                            do {
                                // iterate through the list until we find a free page
                                // TODO: does this introduce serious non-randomness?
                                ++phys_page_to_read;
                                phys_page_to_read %= free_physical_pages.size();
                            }
                            while((phys_page_to_read != starting_page_of_search) && free_physical_pages[phys_page_to_read] != -1);
                        }

                        assert(free_physical_pages[phys_page_to_read] == -1);

                        page_translation[target] = phys_page_to_read;
                        free_physical_pages[phys_page_to_read] = coreid;
                        --free_physical_pages_remaining;
                    }
                }

                // SAUGATA TODO: page size should not always be fixed to 4KB
                return (page_translation[target] << 12) | (addr & ((1 << 12) - 1));
            }
            default:
                assert(false);
        }

    }

    //NOTE(dongjae.lee@kaist.ac.kr): these codes are used for validating whether
    //modeled processor accesses PIM in a coarse-grained manner (Observation 3).
    //To be specific, while Ramulator as-is-stat provides bw per chan, its stats
    //only show the bw of end-to-end, not in time series. The purpose of this function
    //is to characterize the bw change in the timer series manner.
    struct ProfileProperty {
        std::vector<uint64_t> cnt_pim_access; // per channel
        uint64_t interval_cycle;
        uint64_t num_chan;
    };

    ProfileProperty profile_property;

    void init_profile_bw(uint64_t num_chan) {
        for(int i = 0; i < num_chan; i++) {
            profile_property.cnt_pim_access.emplace_back(0);
        }
        profile_property.interval_cycle = 128 * 1000; // dram cycle based
        profile_property.num_chan = num_chan;
    }

    void collect_profile_bw(int channel) {
        profile_property.cnt_pim_access[channel] += 1;
    }

    void print_profile_bw() {
        long dram_cycles = num_dram_cycles.value();

        if (dram_cycles % profile_property.interval_cycle == 0) {
            assert(profile_property.cnt_pim_access.size() == profile_property.num_chan);
            
            //print values 
            printf("%lu, ", dram_cycles);
            for (uint32_t i = 0; i < profile_property.num_chan; i++) {
                printf("%lu, ", profile_property.cnt_pim_access[i]);
            }
            printf("\n");

            //reset values
            for (uint32_t i = 0; i < profile_property.num_chan; i++) {
                profile_property.cnt_pim_access[i] = 0;
            }
        }
    }

private:

    int calc_log2(int val) {
        int n = 0;
        while ((val >>= 1))
            n ++;
        return n;
    }

    int slice_lower_bits(long& addr, int bits) {
        int lbits = addr & ((1<<bits) - 1);
        addr >>= bits;
        return lbits;
    }

    bool get_bit_at(uint64_t addr, uint64_t bit) {
        return (((addr >> bit) & (uint64_t)1) == (uint64_t)1);
    }

    void clear_lower_bits(long& addr, int bits) {
        addr >>= bits;
    }

    long lrand(void) {
        if(sizeof(int) < sizeof(long)) {
            return static_cast<long>(rand()) << (sizeof(int) * 8) | rand();
        }

        return rand();
    }
};

} /*namespace ramulator*/

#endif /*__MEMORY_H*/
