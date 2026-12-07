#include "Processor.h"
#include <stdexcept>

using namespace ramulator;

Trace::Trace(const char* filename) : _file(filename), _trace_name(filename) {
    if (!_file) throw std::runtime_error("Cannot open trace: " + _trace_name);
}

bool Trace::get_filtered_request(long& bubbles, long& address, Request::Type& type,
                                std::vector<long>& dependencies) {
    if (has_write) {
        bubbles = 0;
        address = write_addr;
        type = Request::Type::WRITE;
        dependencies = write_dependencies;
        has_write = false;
        return true;
    }
    std::string line;
    while (std::getline(_file, line)) {
        ++line_number;
        if (line.empty() || line[0] == '#') continue;
        if (line == "end" || line == "end\r") return false;
        const auto fail = [&]() {
            throw std::runtime_error(_trace_name + ":" + std::to_string(line_number)
                                     + ": invalid CPU dependency trace");
        };
        const auto colon = line.find(':');
        if (colon == std::string::npos) fail();
        std::istringstream operation(line.substr(0, colon));
        std::string read_token, write_token, extra;
        if (!(operation >> bubbles >> read_token) || bubbles < 0) fail();
        auto parse_address = [&](const std::string& token) {
            size_t consumed = 0;
            long result = std::stol(token, &consumed, 0);
            if (consumed != token.size()) fail();
            return result;
        };
        address = parse_address(read_token);
        const bool writes = bool(operation >> write_token);
        if (operation >> extra) fail();
        dependencies.clear();
        std::istringstream dependency_stream(line.substr(colon + 1));
        std::string token;
        while (dependency_stream >> token) {
            const long dep = parse_address(token);
            if (dep < 0 || std::find(dependencies.begin(), dependencies.end(), dep) != dependencies.end()) fail();
            dependencies.push_back(dep);
        }
        if (writes != !dependencies.empty()) fail();
        if (writes) {
            write_addr = parse_address(write_token);
            if (write_addr < 0) fail();
            if (address == -1) {
                address = write_addr;
                type = Request::Type::WRITE;
                return true;
            }
            // A combined READ+WRITE record is local to this Trace instance.
            write_dependencies = dependencies;
            has_write = true;
            dependencies.clear();
        }
        if (address < 0) fail();
        type = Request::Type::READ;
        return true;
    }
    return false; // A final newline or explicit "end" is not required.
}
