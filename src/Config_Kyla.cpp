// Kyla - Phase 1: reads and validates config.txt.
#include "Config_Kyla.h"

#include <array>
#include <charconv>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

namespace csopesy {
namespace {
constexpr std::array<const char*, 11> RequiredKeys{
    "num-cpu", "scheduler", "quantum-cycles", "batch-process-freq",
    "min-ins", "max-ins", "delays-per-exec",
    "max-overall-mem", "mem-per-frame",
    "min-mem-per-proc", "max-mem-per-proc"
};

std::uint64_t readNumber(const std::map<std::string, std::string>& values,
                         const std::string& key, std::uint64_t minimum,
                         std::uint64_t maximum) {
    const auto& token = values.at(key);
    std::uint64_t number = 0;
    // Accept decimal digits only, so signs and partial numbers are rejected.
    if (token.empty() || token.find_first_not_of("0123456789") != std::string::npos) {
        throw ConfigError("Setting '" + key + "' requires an unsigned decimal integer.");
    }
    const auto result = std::from_chars(token.data(), token.data() + token.size(), number);
    if (result.ec != std::errc{} || result.ptr != token.data() + token.size() ||
        number < minimum || number > maximum) {
        throw ConfigError("Setting '" + key + "' must be in [" +
                          std::to_string(minimum) + ", " + std::to_string(maximum) + "].");
    }
    return number;
}

bool isPowerOfTwo(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

std::uint64_t readMemorySetting(
    const std::map<std::string, std::string>& values,
    const std::string& key, 
    std::uint64_t minimum = MinMemorySize) {

    const auto number = readNumber(
        values, key, minimum, MaxMemorySize
    );

    if (!isPowerOfTwo(number)) {
        throw ConfigError(
            "Setting '" + key + "' must be a power of two."
        );
    }

    return number;
}
} // namespace

Config parseConfig(std::istream& input) {
    std::map<std::string, std::string> values;
    std::string line;
    std::size_t lineNumber = 0;
    try {
        while (std::getline(input, line)) {
            ++lineNumber;
            std::istringstream tokens(line);
            std::string key, value, extra;
            if (!(tokens >> key)) {
                continue;
            }
            if (key == "delay-per-exec") {
                key = "delays-per-exec";
            }
            bool known = false;
            for (const auto* required : RequiredKeys) {
                known = known || key == required;
            }
            if (!known) {
                throw ConfigError("Unknown setting '" + key + "' on line " +
                                  std::to_string(lineNumber) + ".");
            }
            if (!(tokens >> value) || (tokens >> extra)) {
                throw ConfigError("Setting '" + key + "' on line " +
                                  std::to_string(lineNumber) + " requires exactly one value.");
            }
            if (!values.emplace(key, value).second) {
                throw ConfigError("Duplicate setting '" + key + "'.");
            }
        }
    } catch (const std::ios_base::failure&) {
        throw ConfigError("Unable to read configuration input.");
    }
    if (input.bad() || (input.fail() && !input.eof())) {
        throw ConfigError("Unable to read configuration input.");
    }
    for (const auto* key : RequiredKeys) {
        if (values.count(key) == 0) {
            throw ConfigError("Missing required setting '" + std::string(key) + "'.");
        }
    }

    auto scheduler = values.at("scheduler");
    if (scheduler.size() >= 2 && scheduler.front() == '"' && scheduler.back() == '"') {
        scheduler = scheduler.substr(1, scheduler.size() - 2);
    }
    if (scheduler != "fcfs" && scheduler != "rr") {
        throw ConfigError("Setting 'scheduler' must be \"fcfs\" or \"rr\".");
    }

    Config config{
        readNumber(values, "num-cpu", 1, 128),
        scheduler == "fcfs" ? SchedulerPolicy::Fcfs : SchedulerPolicy::RoundRobin,
        readNumber(values, "quantum-cycles", 1, MaxConfigCycles),
        readNumber(values, "batch-process-freq", 1, MaxConfigCycles),
        readNumber(values, "min-ins", 1, MaxConfigCycles),
        readNumber(values, "max-ins", 1, MaxConfigCycles),
        readNumber(values, "delays-per-exec", 0, MaxConfigCycles),

        // MO2 
        readMemorySetting(values, "max-overall-mem", 64),
        readMemorySetting(values, "mem-per-frame", 8),
        readMemorySetting(values, "min-mem-per-proc", 8),
        readMemorySetting(values, "max-mem-per-proc", 8)
    };
    if (config.minIns > config.maxIns) {
        throw ConfigError("Setting 'min-ins' must be less than or equal to 'max-ins'.");
    }
    
    if (config.maxOverallMem < config.memPerFrame) {
        throw ConfigError(
            "Setting 'max-overall-mem' must be at least 'mem-per-frame'."
        );
    }

    if (config.minMemPerProc > config.maxMemPerProc) {
        throw ConfigError(
            "Setting 'min-mem-per-proc' must be less than or equal to 'max-mem-per-proc'."
        );
    }

    // A process may be larger than physical memory: demand paging keeps only
    // its resident pages in frames, so max-mem-per-proc is not capped here.
    return config;
}

Config loadConfig(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        throw ConfigError("Cannot open configuration file '" + path + "'.");
    }
    return parseConfig(file);
}

} // namespace csopesy
