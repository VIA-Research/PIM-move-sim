#include "Processor.h"
#include <cassert>
#include <stdexcept>

using namespace std;
using namespace ramulator;

Processor::Processor(const Config& sim_config, function<bool(const Request&)> send_dram,
                    function<bool(const Request&)> send_pim, MemoryBase& dram, MemoryBase& pim)
    : ipcs(sim_config.get_core_num(), -1),
    cachesys(new CacheSystem(sim_config, send_dram)),
    llc(l3_size, l3_assoc, l3_blocksz,
         l3_mshr_num, // NOTE(dongjae.lee@kaist.ac.kr): trace_list.size() != num_cores anymore!!! -> modified original code
         Cache::Level::L3, cachesys) {

    assert(cachesys != nullptr);
    assert(sim_config["cache"] == "L3");


    for (int i = 0; i < sim_config.get_core_num(); ++i) {
        cores.emplace_back(new Core(sim_config, i, std::bind(&Cache::send, &llc, std::placeholders::_1),
                                    send_pim, dram, pim));
    }

    for (int i = 0 ; i < sim_config.get_core_num() ; ++i) {
        cores[i]->callback = std::bind(&Processor::receive, this, placeholders::_1);
    }

    assert(cores.size() == sim_config.get_core_num());

    // regStats
    cpu_cycles.name("cpu_cycles")
                .desc("cpu cycle number")
                .precision(0)
                ;
    cpu_cycles = 0;
}

void Processor::tick() {
    cpu_cycles++;

    if((int(cpu_cycles.value()) % (5 * 1000 * 1000)) == 0)
        printf("CPU heartbeat, cycles: %d \n", (int(cpu_cycles.value())));

    cachesys->tick();

    for (auto& core : cores) core->tick();
}

//NOTE(dongjae.lee@kaist.ac.kr): cores[i]->callback = std::bind(&Processor::receive, this, placeholders::_1);
void Processor::receive(Request& req) {
    assert(req.destination == Request::Destination::MEM or req.destination == Request::Destination::PIM);
    assert(req.type == Request::Type::READ or req.type == Request::Type::WRITE);

    if (req.destination == Request::Destination::MEM) llc.callback(req);

    for (unsigned int i = 0 ; i < cores.size() ; ++i) {
        Core* core = cores[i].get();
        core->receive(req);
    }
}

bool Processor::finished() {
    bool all_finished = true;
    for (size_t i = 0; i < cores.size(); ++i) {
        const bool done = cores[i]->finished();
        if (done && ipcs[i] < 0) { ipcs[i] = cores[i]->calc_ipc(); ipc += ipcs[i]; }
        all_finished = all_finished && done;
    }
    return all_finished;
}

Core::Core(const Config& sim_config, int coreid, function<bool(const Request&)> send_mem, function<bool(const Request&)> send_pim,
            MemoryBase& dram, MemoryBase& pim)
    : id(coreid), send_mem(send_mem), send_pim(send_pim), trace_idx(0),
    dram(dram), pim(pim),
    ooo_window(std::stoi(sim_config["data_forward_count"])), data_forward_buffer(std::stoi(sim_config["data_forward_count"])) {
    if (!sim_config["event_log"].empty()) {
        event_log.open(sim_config["event_log"] + ".core" + std::to_string(id) + ".csv");
        if (!event_log) throw std::runtime_error("Cannot open CPU event log");
        event_log << "cycle,event,core,trace,destination,address,dependencies\n";
    }
    //NOTE(dongjae.lee@kaist.ac.kr): Determining which trace should be run on each core is determined by the trace generator, not the simulator
    //Context switching is done within the traces assigned to each core. (If t1, t2, t3 are assigned to core0, only t1, t2, t3 are the candidates)

    assert(sim_config["trace_directory"] != "");
    Config trace_cfg(sim_config["trace_directory"] + "/" + "core" + std::to_string(coreid) + "_trace.cfg");

    context_switch_interval = std::stoi(sim_config["context_switch_interval"]);
    context_switch_overhead = std::stoi(sim_config["context_switch_overhead"]);
    assert(context_switch_interval > 0);
    assert(context_switch_overhead > 0);

    //NOTE(dongjae.lee@kaist.ac.kr): # trace = 0 is possible if single threaded workload is running on multi-core
    assert(std::stoi(trace_cfg["trace_num"]) >= 0);
    for (int i = 0; i < std::stoi(trace_cfg["trace_num"]); i++) {
        assert(trace_cfg["name_id" + std::to_string(i)] != "");
        assert(trace_cfg["dir_id" + std::to_string(i)] != "");

        std::string trace_name = sim_config["trace_directory"] + "/" + trace_cfg["name_id" + std::to_string(i)];
        trace_list.emplace_back(Trace(trace_name.c_str()));
        trace_list.back().set_direction(trace_cfg["dir_id" + std::to_string(i)]);

        tracelist_remain.emplace_back(true);

    }

    assert(trace_list.size() == tracelist_remain.size());

    dram_access_cycles.name("dram_access_cycles_core_" + to_string(id))
                        .desc("DRAM access cycles in dram time domain")
                        .precision(0)
                        ;
    dram_access_cycles = 0;

    pim_access_cycles.name("pim_access_cycles_core_" + to_string(id))
                        .desc("PIM access cycles in pim time domain")
                        .precision(0)
                        ;
    pim_access_cycles = 0;

    cpu_inst.name("cpu_instructions_core_" + to_string(id))
            .desc("cpu instruction number")
            .precision(0)
            ;
    cpu_inst = 0;

    //NOTE(dongjae.lee@kaist.ac.kr): First request starts with trace 0
    if (trace_list.empty()) { more_reqs = false; return; }
    more_reqs = trace_list[trace_idx].get_filtered_request(bubble_cnt, req_addr, req_type, req_dependency_list);
    req_addr = dram.page_allocator(req_addr, id);
    direction = trace_list[trace_idx].get_direction();
    req_trace_idx = trace_idx;

    printf("Core%d - trace%d chosen \n", id, trace_idx);
    assert(direction == "D2P" || direction == "P2D" ||
            direction == "D2D" || direction == "P2P");
    assert(more_reqs && "Trace file should have at least one memory request");
}

double Core::calc_ipc() {
    printf("[%d]retired: %ld, clk, %ld\n", id, retired, clk);
    return (double) retired / clk;
}

void Core::tick() {
    // Advance time, retire, issue ready writes, consume bubbles, issue the next trace request.

    clk++;
    if (trace_list.empty()) return;

    //NOTE(dongjae.lee@kaist.ac.kr): Context switching overhead
    if (is_context_switching) {
        if (context_switching_cnt > 0) {
            context_switching_cnt--;
            return;
        } else {
            is_context_switching = false;
        }
    }

    retired += ooo_window.retire();

    int entry_idx = 0;
    for (auto& entry : ooo_window.get_entry()) {
        if (entry.type == Request::Type::WRITE and entry.is_ready) {
            if (entry.destination == Request::Destination::PIM) {
                Request req(entry.addr, entry.type, callback, id, Request::Destination::PIM);
                if (!send_pim(req)) return;
                writes_issued++;
                log_event("WRITE_ISSUE", entry);
                retired++;
                assert(entry.addr == ooo_window.get_entry().at(entry_idx).addr);
                assert(ooo_window.get_entry().at(entry_idx).is_ready and
                        ooo_window.get_entry().at(entry_idx).type == Request::Type::WRITE);
                ooo_window.erase_fast(ooo_window.get_entry().begin() + entry_idx);
                break;
            } else if (entry.destination == Request::Destination::MEM) {
                Request req(entry.addr, entry.type, callback, id, Request::Destination::MEM);
                if (!send_mem(req)) return;
                writes_issued++;
                log_event("WRITE_ISSUE", entry);
                retired++;
                assert(entry.addr == ooo_window.get_entry().at(entry_idx).addr);
                assert(ooo_window.get_entry().at(entry_idx).is_ready and
                        ooo_window.get_entry().at(entry_idx).type == Request::Type::WRITE);
                ooo_window.erase_fast(ooo_window.get_entry().begin() + entry_idx);
                break;
            } else {}
        }
        entry_idx++;
    }

    if (!more_reqs) {
        return;
    }

    // bubbles (non-memory operations)
    int inserted = 0;
    while (bubble_cnt > 0) {
        if (inserted == ooo_window.ipc) {
            return;
        }
        if (ooo_window.is_full()) {
            return;
        }

        ooo_window.insert(trace_idx, true, -1, Request::Type::COMP);
        
        inserted++;
        bubble_cnt--;
        cpu_inst++;

    }

    trace_idx = context_switch();

    //NOTE(dongjae.lee@kaist.ac.kr): Since PIM address space is a non-cachable region, it needs to bypass cache
    //Samsung HBM-PIM & UPMEM-PIM configures PIM address space to be non-cachable
    if (tracelist_remain[req_trace_idx]) {
        if (req_type == Request::Type::READ) {
            // read request
            if (inserted == ooo_window.ipc) return;
            if (ooo_window.is_full()) return;

            if (direction == "D2P" or direction == "D2D") {
                Request req(req_addr, req_type, callback, id, Request::Destination::MEM);
                if (!send_mem(req)) return; // goes to cache
                ooo_window.insert(req_trace_idx, false, req_addr, Request::Type::READ);
                auto& entry = ooo_window.get_entry().back();
                entry.source = entry.destination = req.destination;
                reads_issued++;
                log_event("READ_ISSUE", entry);
                cpu_inst++;
            } else if (direction == "P2D" or direction == "P2P") {
                Request req(req_addr, req_type, callback, id, Request::Destination::PIM);
                if (!send_pim(req)) return; // directly goes to PIM
                ooo_window.insert(req_trace_idx, false, req_addr, Request::Type::READ);
                auto& entry = ooo_window.get_entry().back();
                entry.source = entry.destination = req.destination;
                reads_issued++;
                log_event("READ_ISSUE", entry);
                cpu_inst++;
            } else {
            }
        } else if (req_type == Request::Type::WRITE) {
            // write request
            if (ooo_window.is_full()) return;

            std::map<long, bool> _dep_list;
            for (auto& dep : req_dependency_list) {
                if (!data_forward_buffer.is_empty()) {
                    if (data_forward_buffer.is_found(ForwardKey(req_trace_idx, dep))) {
                        _dep_list.emplace(dep, true);

                        data_forward_buffer.update(ForwardKey(req_trace_idx, dep));
                        if (data_forward_buffer.is_complete(ForwardKey(req_trace_idx, dep)))
                            data_forward_buffer.pop(ForwardKey(req_trace_idx, dep));
                    } else {
                        _dep_list.emplace(dep, false);
                    }
                } else {
                    _dep_list.emplace(dep, false);
                }
            }
            const bool ready = std::all_of(_dep_list.begin(), _dep_list.end(),
                [](const std::pair<const long, bool>& dep) { return dep.second; });
            ooo_window.insert(req_trace_idx, ready, req_addr, _dep_list, Request::Type::WRITE);
            auto& entry = ooo_window.get_entry().back();
            entry.source = (direction == "D2P" || direction == "D2D") ? Request::Destination::MEM : Request::Destination::PIM;
            entry.destination = (direction == "D2P" || direction == "P2P") ? Request::Destination::PIM : Request::Destination::MEM;
            cpu_inst++;
        } else {
            assert(false && "Expected READ or WRITE");
        }
    }


    assert(0 <= trace_idx && trace_idx < trace_list.size());
    assert(tracelist_remain[trace_idx]);

    tracelist_remain[trace_idx] = trace_list[trace_idx].get_filtered_request(bubble_cnt, req_addr, req_type, req_dependency_list);
    direction = trace_list[trace_idx].get_direction();
    req_trace_idx = trace_idx;

    more_reqs = std::any_of(tracelist_remain.begin(), tracelist_remain.end(), [](bool v) { return v; });

    assert(req_addr != -1);
    assert(direction == "D2P" or direction == "P2D" or direction == "D2D" or direction == "P2P");

    if (req_addr != -1) {
        req_addr = dram.page_allocator(req_addr, id);
    }
}

// Existing memory requests keep their trace identity while the core changes traces.
int Core::context_switch() {
    if (clk % context_switch_interval == 0 || !tracelist_remain[trace_idx]) {
        for (size_t offset = 1; offset <= trace_list.size(); ++offset) {
            const int next = (trace_idx + offset) % trace_list.size();
            if (!tracelist_remain[next]) continue;
            if (next != trace_idx) {
                context_switching_cnt = context_switch_overhead;
                is_context_switching = true;
                printf("Core%d - trace%d chosen \n", id, next);
            }
            return next;
        }
    }
    return trace_idx;
}

bool Core::finished() {
    return !more_reqs && ooo_window.is_empty();
}

void Core::receive(Request& req) {
    if (req.type == Request::Type::READ) {
        for (const auto& entry : ooo_window.get_entry()) {
            if (entry.type == Request::Type::READ && !entry.is_ready && entry.source == req.destination &&
                (entry.addr & ~(block_size - 1l)) == (req.addr & ~(block_size - 1l)))
                log_event("READ_COMPLETE", entry);
        }
        ooo_window.set_ready(data_forward_buffer, req, ~(block_size - 1l));
    }

    if (req.destination == Request::Destination::MEM) {
        if (req.arrive != -1 && req.depart > dram_last) {
            dram_access_cycles += (req.depart - max(dram_last, req.arrive));
            dram_last = req.depart;
        }
    } else if (req.destination == Request::Destination::PIM) {
        if (req.arrive != -1 && req.depart > pim_last) {
            pim_access_cycles += (req.depart - max(pim_last, req.arrive));
            pim_last = req.depart;
        }
    } else {
        assert(false && "Request object destination must be only MEM or PIM");
    }
}

long OoOWindow::retire() {
    if (is_empty()) { return 0; }
    // need to erase ooowindow entry for read & comp operations
    int retired_inst = 0;
    for (int i = 0; i < ooowindow_entries_.size(); i++) {
        if (retired_inst == ipc)
            break;
        if (ooowindow_entries_[i].type != Request::Type::WRITE and ooowindow_entries_[i].is_ready) {
            //ooowindow_entries_.erase(ooowindow_entries_.begin() + i);
            erase_fast(ooowindow_entries_.begin() + i);
            retired_inst++;
            --i;
        }
    }
    return retired_inst;
}

void OoOWindow::set_ready(DataForwardBuffer& buffer, const Request& req, long mask) {
    std::map<ForwardKey, int> completed;
    for (auto& entry : ooowindow_entries_) {
        if (entry.type == Request::Type::READ && !entry.is_ready && entry.source == req.destination &&
            (entry.addr & mask) == (req.addr & mask)) {
            entry.is_ready = true;
            completed.emplace(ForwardKey(entry.trace_idx, entry.addr), 0);
        }
    }
    for (auto& item : completed) {
        for (auto& entry : ooowindow_entries_) {
            if (entry.type != Request::Type::WRITE || entry.trace_idx != item.first.first ||
                entry.source != req.destination) continue;
            auto dep = entry.dependency_list.find(item.first.second);
            if (dep != entry.dependency_list.end() && !dep->second) {
                dep->second = true;
                item.second++;
            }
        }
        if (item.second < data_forward_threshold_)
            buffer.push(item.first, item.second);
    }
    for (auto& entry : ooowindow_entries_) {
        if (entry.type == Request::Type::WRITE)
            entry.is_ready = std::all_of(entry.dependency_list.begin(), entry.dependency_list.end(),
                [](const std::pair<const long, bool>& dep) { return dep.second; });
    }
}

void Core::log_event(const char* event, const OoOWindowEntry& entry) {
    if (!event_log.is_open()) return;
    event_log << clk << ',' << event << ',' << id << ',' << entry.trace_idx << ','
              << (entry.destination == Request::Destination::MEM ? "MEM" : "PIM") << ',' << entry.addr << ',';
    bool first = true;
    for (const auto& dep : entry.dependency_list) {
        if (!first) event_log << ';';
        event_log << dep.first;
        first = false;
    }
    event_log << '\n';
}

