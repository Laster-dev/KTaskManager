#pragma once

#include "ktm/models.hpp"
#include "ktm/process_collector.hpp"

#include <cstdint>
#include <memory>
#include <unordered_map>

namespace ktm {

class PerformanceCollector {
public:
    PerformanceCollector();
    ~PerformanceCollector();

    PerformanceCollector(const PerformanceCollector&) = delete;
    PerformanceCollector& operator=(const PerformanceCollector&) = delete;

    // Collects CPU, Memory, Disk, Network, GPU metrics and updates 60s ring buffers.
    // Also outputs per-PID GPU usage so ProcessCollector can attach GPU % to processes.
    void collect(
        PerformanceSnapshot& out_perf,
        uint32_t process_count,
        uint32_t thread_count,
        uint32_t handle_count,
        std::unordered_map<uint32_t, ProcessGpuUsage>& out_gpu_by_pid);

    // Ultra-lightweight collection (CPU + Memory + Network totals only, < 1ms, 0 MB PDH/DXGI/NVML).
    void collect_light(
        PerformanceSnapshot& out_perf,
        uint32_t process_count,
        uint32_t thread_count,
        uint32_t handle_count);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
