#pragma once

#include "ktm/models.hpp"
#include "ktm/network_monitor.hpp"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ktm {

struct ProcessGpuUsage {
    double gpu_percent = 0.0;
    uint64_t dedicated_bytes = 0;
    uint64_t shared_bytes = 0;
    std::string top_engine;
};

class ProcessCollector {
public:
    ProcessCollector();
    ~ProcessCollector();

    ProcessCollector(const ProcessCollector&) = delete;
    ProcessCollector& operator=(const ProcessCollector&) = delete;

    // Collects all processes and builds grouped view.
    // When fast_initial is true, skips slow disk/token metadata (GetFileVersionInfoW, etc.)
    // so Tick 1 publishes the process table in < 20ms.
    void collect(
        std::vector<ProcessInfo>& out_processes,
        std::vector<ProcessGroup>& out_groups,
        const std::unordered_map<uint32_t, ProcessGpuUsage>* gpu_usage_by_pid = nullptr,
        const std::unordered_map<uint32_t, ProcessNetworkRate>* net_rates_by_pid = nullptr,
        bool fast_initial = false);

    // Pure logic helpers (directly unit-testable)
    static std::vector<ProcessGroup> build_process_groups(const std::vector<ProcessInfo>& processes);
    static void append_system_pseudo_groups(
        std::vector<ProcessGroup>& groups,
        double dpc_isr_cpu_percent = 0.0);

    [[nodiscard]] double last_dpc_isr_cpu_percent() const noexcept { return last_dpc_isr_cpu_percent_; }

    static double compute_cpu_percent(
        uint64_t delta_proc_100ns,
        uint64_t delta_wall_100ns,
        uint32_t logical_processors) noexcept;

    static double compute_cycle_cpu_percent(
        uint64_t delta_proc_cycles,
        uint64_t total_system_cycles) noexcept;

    static PowerUsageLevel estimate_power_usage(
        double cpu_percent,
        double gpu_percent,
        double disk_bytes_per_sec) noexcept;

    static double estimate_power_score(
        double cpu_percent,
        double gpu_percent,
        double disk_bytes_per_sec) noexcept;

    // Updates ProcessInfo::power_usage and power_usage_trend for every process from the
    // current CPU/GPU/disk values (EMA of the power score drives the trend).
    // Must be called once per sample tick after final CPU/GPU/disk values are known.
    void update_power_trends(std::vector<ProcessInfo>& processes);

private:
    struct ProcessKey {
        uint32_t pid = 0;
        uint64_t create_time_100ns = 0;

        bool operator==(const ProcessKey& o) const noexcept {
            return pid == o.pid && create_time_100ns == o.create_time_100ns;
        }
    };

    struct ProcessKeyHash {
        std::size_t operator()(const ProcessKey& k) const noexcept {
            return (static_cast<std::size_t>(k.pid) * 1315423911ULL) ^
                   static_cast<std::size_t>(k.create_time_100ns);
        }
    };

    struct StaticProcessCache {
        std::string image_path;
        std::string display_name;
        std::string publisher;
        std::string command_line;
        std::string user_name;
        std::string package_full_name;
        std::string aumid;
        ProcessArchitecture arch = ProcessArchitecture::Unknown;
        IntegrityLevel integrity = IntegrityLevel::Unknown;
        bool is_elevated = false;
        bool is_uac_virtualized = false;
        bool is_immersive = false;
        bool is_immersive_broker = false;
        bool is_critical_system = false;
        bool is_windows_os_binary = false;
        bool dep_enabled = false;
    };

    struct PrevProcessSample {
        uint64_t cycle_time = 0;
        uint64_t cpu_time_100ns = 0;
        uint64_t io_read_bytes = 0;
        uint64_t io_write_bytes = 0;
    };

    struct CachedVersionInfo {
        std::string display_name;
        std::string publisher;
        bool is_windows_os_binary = false;
    };

    uint32_t logical_processors_ = 1;
    uint32_t own_pid_ = 0;
    uint32_t own_session_id_ = 0;
    uint64_t last_sample_time_100ns_ = 0;
    uint64_t prev_dpc_isr_cycle_time_ = 0;
    bool has_prev_dpc_isr_ = false;
    double last_dpc_isr_cpu_percent_ = 0.0;
    void* work_unit_query_ = nullptr;   // HANDLE from PerfOpenQueryHandle for {dd36a036-c923-4794-b696-70577630b5cf}
    std::vector<uint8_t> work_unit_buf_; // Reused buffer for PerfQueryCounterData
    std::vector<uint8_t> sys_info_buf_; // Reused across ticks; 4KB-aligned growth per WdcQueryProcessInformation
    std::unordered_map<ProcessKey, StaticProcessCache, ProcessKeyHash> static_cache_;
    std::unordered_map<std::string, CachedVersionInfo> version_cache_; // Keyed by lowercased image_path
    std::unordered_map<ProcessKey, PrevProcessSample, ProcessKeyHash> prev_samples_;

    struct PowerTrendSample {
        double ema_score = 0.0;
        uint64_t last_tick = 0;
        bool initialized = false;
    };
    uint64_t power_trend_tick_ = 0;
    std::unordered_map<ProcessKey, PowerTrendSample, ProcessKeyHash> power_trend_samples_;
};

} // namespace ktm
