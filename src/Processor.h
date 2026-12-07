#ifndef __PROCESSOR_H
#define __PROCESSOR_H

#include "CPUConfig.h"
#include <memory>
#include <queue>

#include "Cache.h"
#include "Config.h"
#include "Memory.h"
#include "Request.h"
#include "Statistics.h"
#include <iostream>
#include <sstream>
#include <vector>
#include <set>
#include <fstream>
#include <string>
#include <ctype.h>
#include <functional>
#include <algorithm>

namespace ramulator 
{

class Trace {
public:
    Trace(const char* trace_fname);
    
    // bubbles read_address [write_address] : dependency_addresses
    bool get_filtered_request(long& bubble_cnt, long& req_addr, Request::Type& req_type, std::vector<long>& req_dep_list);

    //NOTE(dongjae.lee@kaist.ac.kr): D2P, P2D, D2D, P2P
    std::string get_direction() { return _direction; };
    void set_direction(std::string direction) { _direction = direction; };


private:
    std::ifstream _file;
    std::string _trace_name;
    std::string _direction;
    bool has_write = false;
    long write_addr = 0;
    std::vector<long> write_dependencies;
    size_t line_number = 0;
};

//NOTE(dongjae.lee@kaist.ac.kr): New version of instruction window that considers dependency between instructions
using ForwardKey = std::pair<int, long>; // trace index, source address

class DataForwardBuffer {
public:
    const int depth = 32 * 1024;
    DataForwardBuffer(int threshold) : threshold_(threshold) { assert(threshold_ > 0); }

    bool is_full() const { return entries_.size() == depth; }
    bool is_empty() const { return entries_.size() == 0; }

    std::map<ForwardKey, int>& get_entry() { return entries_; }

    bool can_push() { return !is_full(); }
    bool can_pop() { return !is_empty(); }

    bool is_found(ForwardKey addr) {
        auto it = entries_.find(addr);
        return it != entries_.end();
    }

    bool is_complete(ForwardKey addr) {
        assert(entries_[addr] <= threshold_);
        if (entries_[addr] == threshold_) { return true; }
        else { return false; }
    }

    void update(ForwardKey addr) {
        assert(0 <= entries_[addr] and entries_[addr] < threshold_);
        entries_[addr] += 1;
    }
    
    void push(ForwardKey addr, int cnt) {
        assert(0 <= cnt and cnt < threshold_);
        assert(!is_full());
        entries_[addr] = cnt;
    }
    
    void pop(ForwardKey addr) {
        assert(!is_empty());
        entries_.erase(addr);
    }
    
private:
    //std::set<long> entries_;
    std::map<ForwardKey, int> entries_; // <forwarded address, counter>
    int threshold_;
};

class OoOWindowEntry {
public:
    OoOWindowEntry(int _trace_idx, bool _ready, long _addr, std::map<long, bool> _dep_list, 
                    Request::Type _type=Request::Type::MAX) 
        : trace_idx(_trace_idx), is_ready(_ready), addr(_addr), dependency_list(_dep_list), type(_type) {
        assert(type != Request::Type::MAX);

        if (type == Request::Type::READ) { assert(dependency_list.size() == 0 and !_ready); }
        else if (type == Request::Type::WRITE) { assert(dependency_list.size() != 0); }
        else if (type == Request::Type::COMP) { assert(dependency_list.size() == 0 and _ready); }
    }
    
    int trace_idx;
    long addr;
    bool is_ready;
    std::map<long, bool> dependency_list;
    Request::Type type;
    Request::Destination source = Request::Destination::MAX;
    Request::Destination destination = Request::Destination::MAX;
};

class OoOWindow {
public:
    //Config of Intel Xeon CascadeLake
    const int ipc = CPUConfig::max_ipc(); // verified
    const int depth = CPUConfig::instruction_window(); // depth = instruction window

    OoOWindow(int df_count) {
        assert(df_count== 1 or df_count == 8);
        data_forward_threshold_ = df_count;
    }
    bool is_full() const { return ooowindow_entries_.size() == depth; }
    bool is_empty() const { return ooowindow_entries_.size() == 0; }
    bool is_entry_all_waiting() {
        for (const auto& entry : ooowindow_entries_) {
            if (entry.is_ready)
                return false;
        }
        return true;
    }

    void insert(int _trace_idx, bool _ready, long _addr, Request::Type _type=Request::Type::MAX) {
        assert(!is_full());
        assert(_type == Request::Type::COMP or _type == Request::Type::READ);
        std::map<long, bool> _dep_list;
        ooowindow_entries_.emplace_back(OoOWindowEntry(_trace_idx, _ready, _addr, _dep_list, _type));
    }
    void insert(int _trace_idx, bool _ready, long _addr, std::map<long, bool> _dep_list, 
                Request::Type _type=Request::Type::MAX) {
        assert(!is_full());
        assert(_type == Request::Type::WRITE);
        ooowindow_entries_.emplace_back(OoOWindowEntry(_trace_idx, _ready, _addr, _dep_list, _type));
    }

    void erase_fast(typename std::vector<OoOWindowEntry>::iterator it) {
        std::swap(*it, ooowindow_entries_.back());
        ooowindow_entries_.pop_back();
    }

    long retire();
    void set_ready(DataForwardBuffer& data_forward_buffer, const Request& req, long mask);

    std::vector<OoOWindowEntry>& get_entry() { return ooowindow_entries_; }

private:
    std::vector<OoOWindowEntry> ooowindow_entries_;
    int data_forward_threshold_;
};

class Core {
public:
    long clk = 0;
    long retired = 0;
    int id = 0;

    function<bool(const Request&)> send_mem;
    function<bool(const Request&)> send_pim;

    Core(const Config& configs, int coreid, function<bool(const Request&)> send_mem, function<bool(const Request&)> send_pim,
        MemoryBase& dram, MemoryBase& pim);
    void tick();
    void receive(Request& req);
    void log_event(const char* event, const OoOWindowEntry& entry);
    long reads_issued = 0;
    long writes_issued = 0;
    double calc_ipc();
    bool finished();
    int context_switch();

    function<void(Request&)> callback;

    int trace_idx;
    static constexpr long block_size = 64;

private:
    std::ofstream event_log;
    std::vector<Trace> trace_list;
    OoOWindow ooo_window;
    DataForwardBuffer data_forward_buffer;

    //NOTE(dongjae.lee@kaist.ac.kr): Used for each request send to Cache or PIM
    std::string direction;

    //NOTE(dongjae.lee@kaist.ac.kr): Context switching related variables
    uint64_t context_switch_interval = -1;
    uint64_t context_switch_overhead = -1;
    
    bool is_context_switching = false;
    uint64_t context_switching_cnt = -1;

    long bubble_cnt;
    long req_addr = -1;
    Request::Type req_type;
    std::vector<long> req_dependency_list;
    int req_trace_idx = -1;
    // -------------------------------------------------
    std::vector<bool> tracelist_remain;
    bool more_reqs = false;
    long dram_last = 0;
    long pim_last = 0;

    ScalarStat dram_access_cycles;
    ScalarStat pim_access_cycles;
    ScalarStat cpu_inst;

    MemoryBase& dram;
    MemoryBase& pim;
};

class Processor {
public:
    Processor(const Config& configs, function<bool(const Request&)> send_dram, 
                function<bool(const Request&)> send_pim, MemoryBase& dram, MemoryBase& pim);
    void tick();
    void receive(Request& req);
    bool finished();

    std::vector<std::unique_ptr<Core>> cores;
    std::vector<double> ipcs;
    double ipc = 0;

    // NOTE(dongjae.lee@kaist.ac.kr): While L3 size is 1.375 per core block & 11-way associative, it has been approximated due to simplicity
    int l3_size = 1 << 23;
    int l3_assoc = 1 << 4;
    int l3_blocksz = 1 << 6;
    int l3_mshr_num = 512;

    std::shared_ptr<CacheSystem> cachesys;
    Cache llc;

    ScalarStat cpu_cycles;
};

}
#endif /* __PROCESSOR_H */
