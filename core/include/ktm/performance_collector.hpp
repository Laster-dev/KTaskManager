#pragma once

#include "ktm/models.hpp"
#include "ktm/process_collector.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace ktm {

class PerformanceCollector {
public:
    PerformanceCollector();
    ~PerformanceCollector();

    PerformanceCollector(const PerformanceCollector&) = delete;
    PerformanceCollector& operator=(const PerformanceCollector&) = delete;

    // Starts parallel background discovery of slow hardware (disks, GPUs, EMI, battery, WLAN).
    // Idempotent; safe to call before collect(). Invokes on_ready once hardware is initialized.
    void start_hardware_init_async(std::function<void()> on_ready = {});
    [[nodiscard]] bool is_hardware_ready() const noexcept;

    // Collects CPU, Memory, Disk, Network, GPU metrics and updates 60s ring buffers.
    // Also outputs per-PID GPU usage so ProcessCollector can attach GPU % to processes.
    // Optional known_pids avoids redundant CreateToolhelp32Snapshot process enumeration.
    void collect(
        PerformanceSnapshot& out_perf,
        uint32_t process_count,
        uint32_t thread_count,
        uint32_t handle_count,
        std::unordered_map<uint32_t, ProcessGpuUsage>& out_gpu_by_pid,
        const std::vector<uint32_t>* known_pids = nullptr);

    // Ultra-fast Tick 1 collection (CPU + Memory + fast GetIfTable2 network totals only, ~1ms).
    // Never blocks on slow hardware discovery, WLAN RPC, or ACPI battery EC IOCTLs.
    void collect_fast_initial(
        PerformanceSnapshot& out_perf,
        uint32_t process_count,
        uint32_t thread_count,
        uint32_t handle_count);

    // Ultra-lightweight collection (CPU + Memory + Network totals only, < 1ms, 0 MB PDH/DXGI/NVML).
    void collect_light(
        PerformanceSnapshot& out_perf,
        uint32_t process_count,
        uint32_t thread_count,
        uint32_t handle_count);

    struct NetworkInterfaceFilterInput {
        bool filter_interface = false;
        bool hardware_interface = false;
        bool endpoint_interface = false;
        uint32_t if_type = 0;
        uint32_t oper_status = 0; // IF_OPER_STATUS
        bool ip_table_available = false;
        bool in_ip_table = false;
    };

    // Decides whether a GetIfTable2 interface row should be reported in PerformanceSnapshot::networks.
    // Preserves active physical NICs without TCP/IP bindings (e.g. Hyper-V External Switch / bridge)
    // as well as active IP-bound virtual adapters (e.g. Hyper-V vEthernet, VPN).
    [[nodiscard]] static bool should_include_network_interface(
        const NetworkInterfaceFilterInput& in) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
