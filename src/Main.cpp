#include "Processor.h"
#include "DDR4.h"
#include <filesystem>
#include <stdexcept>

using namespace ramulator;
namespace fs = std::filesystem;
namespace ramulator { bool warmup_complete = true; }

static void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

static void make_parent(const std::string& filename) {
    const auto parent = fs::path(filename).parent_path();
    if (!parent.empty()) fs::create_directories(parent);
}

static std::unique_ptr<Memory<DDR4>> make_memory(const Config& config) {
    auto* spec = new DDR4(config["org"], config["speed"]);
    spec->set_channel_number(config.get_channels());
    spec->set_rank_number(config.get_ranks());
    std::vector<Controller<DDR4>*> controllers;
    for (int c = 0; c < config.get_channels(); ++c) {
        auto* channel = new DRAM<DDR4>(spec, DDR4::Level::Channel);
        channel->id = c;
        channel->regStats("");
        controllers.push_back(new Controller<DDR4>(config, channel));
    }
    return std::unique_ptr<Memory<DDR4>>(new Memory<DDR4>(config, controllers));
}

static int run(const fs::path& config_path) {
    Config config(config_path.string());
    const std::pair<const char*, const char*> defaults[] = {
        {"simulation_type", "TRACE_CPU"}, {"finish_check_num_cores", "0"},
        {"num_contentions", "0"}, {"cache", "L3"}, {"translation", "None"},
        {"early_exit", "off"}, {"expected_limit_insts", "0"}, {"warmup_insts", "0"},
        {"context_switch_interval", "5000000"}, {"context_switch_overhead", "10000"},
        {"max_cpu_cycles", "100000000"}
    };
    for (const auto& option : defaults)
        if (!config.contains(option.first)) config.add(option.first, option.second);
    for (const auto* key : {"dram_configs_file", "pim_configs_file", "trace_directory",
                           "dram_mapping", "pim_mapping", "output_filename", "num_cores",
                           "data_forward_count", "cpu_tick", "dram_tick", "pim_tick"})
        require(!config[key].empty(), std::string("Missing configuration: ") + key);

    require(config["simulation_type"] == "TRACE_CPU", "Only TRACE_CPU is supported");
    require(config["cache"] == "L3", "CPU traces require cache = L3");
    require(config["translation"] == "None", "Dependency addresses require translation = None");
    require(config["early_exit"] == "off" && config["warmup_insts"] == "0" &&
            config["expected_limit_insts"] == "0" && config["finish_check_num_cores"] == "0" &&
            config["num_contentions"] == "0", "This executable simulates complete CPU copy traces; use zero warmup/contention/limits and early_exit = off");
    require(config.get_cpu_tick() > 0 && config.get_dram_tick() > 0 &&
            config.get_dram_tick() == config.get_pim_tick(), "DRAM and PIM tick rates must match");
    const int cores = std::stoi(config["num_cores"]);
    require(cores > 0, "num_cores must be positive");
    const int forwarding = std::stoi(config["data_forward_count"]);
    require(forwarding == 1 || forwarding == 8, "data_forward_count must be 1 or 8");
    config.set_core_num(cores);
    const auto base = fs::absolute(config_path).parent_path();
    for (const auto* key : {"dram_configs_file", "pim_configs_file", "trace_directory",
                           "dram_mapping", "pim_mapping", "output_filename", "event_log"}) {
        if (!config[key].empty() && config[key] != "defaultmapping")
            config.set(key, (base / config[key]).lexically_normal().string());
    }
    const std::string output = config["output_filename"];
    make_parent(output);
    if (!config["event_log"].empty()) make_parent(config["event_log"]);
    Stats::statlist.output(output + ".stats");

    Config dram_config(config["dram_configs_file"]), pim_config(config["pim_configs_file"]);
    require(dram_config["standard"] == "DDR4" && pim_config["standard"] == "UPMEM_PIM",
            "Expected DDR4 and UPMEM_PIM memory configurations");
    for (auto* memory : {&dram_config, &pim_config}) {
        memory->set_core_num(cores);
        memory->set("simulation_type", "TRACE_CPU");
        memory->set("translation", "None");
        memory->set("cmd_trace_prefix", output + (memory == &dram_config ? ".dram-" : ".pim-"));
    }
    dram_config.set("mapping", config["dram_mapping"]);
    pim_config.set("mapping", config["pim_mapping"]);
    auto dram = make_memory(dram_config);
    auto pim = make_memory(pim_config);
    Processor processor(config, [&](const Request& req) { return dram->send(req); },
                        [&](const Request& req) { return pim->send(req); }, *dram, *pim);
    const long cpu_tick = config.get_cpu_tick(), memory_tick = config.get_dram_tick();
    const long max_cycles = std::stol(config["max_cpu_cycles"]);
    require(max_cycles > 0, "max_cpu_cycles must be positive");
    for (long tick = 0;; ++tick) {
        if (tick % memory_tick == 0) {
            processor.tick();
            ++Stats::curTick;
            if (processor.finished() && !processor.cachesys->pending() &&
                dram->pending_requests() == 0 && pim->pending_requests() == 0) break;
            if (Stats::curTick >= max_cycles)
                throw std::runtime_error("max_cpu_cycles reached: check trace dependencies and data_forward_count");
        }
        if (tick % cpu_tick == 0) {
            dram->tick();
            pim->tick();
        }
    }
    dram->finish();
    pim->finish();
    Stats::statlist.printall();
    long reads = 0, writes = 0;
    for (const auto& core : processor.cores) {
        reads += core->reads_issued;
        writes += core->writes_issued;
    }
    std::ofstream summary(output + ".json");
    require(bool(summary), "Cannot open simulation summary");
    summary << "{\n  \"cpu_cycles\": " << Stats::curTick
            << ",\n  \"memory_cycles\": " << dram->cycle_count()
            << ",\n  \"cpu_reads\": " << reads << ",\n  \"cpu_writes\": " << writes
            << ",\n  \"dram_reads\": " << dram->read_count() << ",\n  \"dram_writes\": " << dram->write_count()
            << ",\n  \"pim_reads\": " << pim->read_count() << ",\n  \"pim_writes\": " << pim->write_count()
            << ",\n  \"dram_pending\": " << dram->pending_requests()
            << ",\n  \"pim_pending\": " << pim->pending_requests()
            << ",\n  \"cache_pending\": " << (processor.cachesys->pending() ? 1 : 0) << "\n}\n";
    std::cout << "Completed: " << Stats::curTick << " CPU cycles, " << reads << " reads, "
              << writes << " writes. Results: " << output << ".{stats,json}\n";
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <simulation.cfg>\n";
        return 1;
    }
    try { return run(argv[1]); }
    catch (const std::exception& error) {
        std::cerr << "Simulation error: " << error.what() << '\n';
        return 1;
    }
}
