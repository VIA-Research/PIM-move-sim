#ifndef __CONFIG_H
#define __CONFIG_H

#include <string>
#include <fstream>
#include <vector>
#include <map>
#include <iostream>
#include <cassert>
#include <algorithm>

namespace ramulator
{

class Config {

private:
    std::map<std::string, std::string> options;
    int channels;
    int ranks;
    int subarrays;
    int cpu_tick;
    int dram_tick;
    int pim_tick;
    int core_num = 0;
    long expected_limit_insts = 0;
    long warmup_insts = 0;

public:
    Config() {}
    Config(const std::string& fname);

    enum class MEM_TYPE : int
    { 
        DRAM, PIM
    };

    void parse(const std::string& fname);

    std::map<std::string, std::string> get_options() {
        return options;      
    }

    std::string operator [] (const std::string& name) const {
      if (options.find(name) != options.end()) {
        return (options.find(name))->second;
      } else {
        return "";
      }
    }

    bool contains(const std::string& name) const {
      if (options.find(name) != options.end()) {
        return true;
      } else {
        return false;
      }
    }

    void add (const std::string& name, const std::string& value) {
      if (!contains(name)) {
        options.insert(make_pair(name, value));
      } else {
        printf("ramulator::Config::add options[%s] already set.\n", name.c_str());
      }
    }

    void set(const std::string& key, const std::string& value) { options[key] = value; }

    void set_core_num(int _core_num) {core_num = _core_num;}

    int get_channels() const { 
        assert(channels > 0);
        return channels;
    }
    int get_subarrays() const {
        return subarrays;
    }
    int get_ranks() const {
        assert(ranks > 0);
        return ranks;
    }
    int get_cpu_tick() const {
        assert(cpu_tick > 0);
        return cpu_tick;
    }
    int get_dram_tick() const {
        assert(dram_tick > 0);
        return dram_tick;
    }
    int get_pim_tick() const {
        assert(pim_tick > 0);
        return pim_tick;
    }
    int get_core_num() const {
        assert(core_num > 0);
        return core_num;
    }

    long get_expected_limit_insts() const { return expected_limit_insts; }
    long get_warmup_insts() const { return warmup_insts; }

    bool has_l3_cache() const {
      if (options.find("cache") != options.end()) {
        const std::string& cache_option = (options.find("cache"))->second;
        return (cache_option == "all") || (cache_option == "L3");
      } else {
        return false;
      }
    }

    bool has_core_caches() const {
      if (options.find("cache") != options.end()) {
        const std::string& cache_option = (options.find("cache"))->second;
        return (cache_option == "all" || cache_option == "L1L2");
      } else {
        return false;
      }
    }

    bool is_early_exit() const {
      // the default value is true
      if (options.find("early_exit") != options.end()) {
        if ((options.find("early_exit"))->second == "off") {
          return false;
        }
        return true;
      }
      return true;
    }

    bool is_contender_memory_access() const {
      // the default value is false
      if (options.find("is_contention_memory_access") != options.end()) {
        if ((options.find("is_contention_memory_access"))->second == "on") {
          return true;
        }
        return false;
      }
      return false;
    }

    bool calc_weighted_speedup() const {
      return (expected_limit_insts != 0);
    }

    bool record_cmd_trace() const {
      // the default value is false
      if (options.find("record_cmd_trace") != options.end()) {
        if ((options.find("record_cmd_trace"))->second == "on") {
          return true;
        }
        return false;
      }
      return false;
    }

    bool print_cmd_trace() const {
      // the default value is false
      if (options.find("print_cmd_trace") != options.end()) {
        if ((options.find("print_cmd_trace"))->second == "on") {
          return true;
        }
        return false;
      }
      return false;
    }
};


} /* namespace ramulator */

#endif /* _CONFIG_H */

