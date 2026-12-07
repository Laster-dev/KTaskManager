#pragma once

#include "ktm/models.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ktm {

class AppHistoryCollector {
public:
    AppHistoryCollector();
    ~AppHistoryCollector() = default;

    // Updates live AppX usage deltas from current process snapshot and outputs history list
    void collect(
        const std::vector<ProcessInfo>& processes,
        double sample_interval_sec,
        std::vector<AppHistoryEntry>& out_history);

    void reset_history();

private:
    void scan_installed_packages();

    std::unordered_map<std::string, AppHistoryEntry> entries_;
    std::unordered_map<uint32_t, uint64_t> prev_pid_cpu_100ns_;
    bool scanned_ = false;
};

} // namespace ktm
