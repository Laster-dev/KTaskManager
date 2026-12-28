#pragma once

#include "ktm/models.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ktm {

class AppHistoryCollector {
public:
    AppHistoryCollector();
    ~AppHistoryCollector();

    AppHistoryCollector(const AppHistoryCollector&) = delete;
    AppHistoryCollector& operator=(const AppHistoryCollector&) = delete;

    // Persisted local reset timestamp (Windows FILETIME UTC: 100ns intervals since 1601-01-01)
    void set_reset_time_ft(uint64_t reset_ft);
    [[nodiscard]] uint64_t reset_time_ft() const noexcept;
    [[nodiscard]] uint64_t effective_reset_time_ft() const noexcept;

    // Optional callback invoked when background package scan / SRUM load completes
    void set_on_ready_callback(std::function<void()> cb);

    // Pre-warms package scan + SRUM load on a low-priority background thread (non-blocking)
    void prewarm_async();

    // Stop and join background worker thread cleanly (must be called before callback targets are destroyed)
    void stop();

    // Updates live AppX usage deltas from current process snapshot and outputs history list
    void collect(
        const std::vector<ProcessInfo>& processes,
        double sample_interval_sec,
        std::vector<AppHistoryEntry>& out_history);

    void reset_history();
    [[nodiscard]] bool is_srum_loaded() const noexcept;
    [[nodiscard]] std::string srum_status() const;

    // Helper: read Windows 11 Task Manager's AppHistoryLastResetTime from settings.json (0 if unavailable)
    [[nodiscard]] static uint64_t read_system_taskmgr_reset_time_ft();

private:
    void start_background_load_locked();
    void apply_pending_bg_locked();
    void sync_external_reset_time_locked();

    mutable std::mutex mutex_;
    std::unordered_map<std::string, AppHistoryEntry> entries_;
    struct CpuBaseline {
        uint64_t created;
        uint64_t cpu_100ns;
    };
    std::unordered_map<uint32_t, CpuBaseline> prev_pid_cpu_;
    std::unordered_map<std::string, uint32_t> cpu_remainder_100ns_;
    bool packages_scanned_ = false;
    bool bg_started_ = false;
    bool srum_loaded_ = false;
    bool suppress_initial_cpu_add_ = false;
    std::string srum_status_;

    uint64_t local_reset_time_ft_ = 0;
    uint64_t external_reset_time_ft_ = 0;
    uint64_t last_external_check_ms_ = 0;
    uint64_t reset_generation_ = 0;

    struct PendingPackages {
        bool ready = false;
        std::unordered_map<std::string, AppHistoryEntry> items;
    };
    struct PendingSrum {
        bool ready = false;
        bool loaded = false;
        uint64_t generation = 0;
        std::string status;
        std::unordered_map<std::string, AppHistoryEntry> items;
    };

    PendingPackages pending_packages_;
    PendingSrum pending_srum_;
    std::function<void()> on_ready_cb_;
    std::atomic<bool> stop_requested_{false};
    std::thread bg_thread_;
};

} // namespace ktm
