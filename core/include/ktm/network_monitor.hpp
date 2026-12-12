#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>

namespace ktm {

struct ProcessNetworkRate {
    double send_bytes_per_sec = 0.0;
    double recv_bytes_per_sec = 0.0;
    double total_bytes_per_sec = 0.0;
    // Physical disk bytes/sec from the same kernel logger (DiskIo events).
    double disk_bytes_per_sec = 0.0;
};

// Lightweight ETW-based per-process TCP/UDP network throughput monitor.
// Active when running as Administrator (or Performance Log Users); gracefully no-ops otherwise.
class ProcessNetworkMonitor {
public:
    ProcessNetworkMonitor();
    ~ProcessNetworkMonitor();

    ProcessNetworkMonitor(const ProcessNetworkMonitor&) = delete;
    ProcessNetworkMonitor& operator=(const ProcessNetworkMonitor&) = delete;

    bool start();
    void stop();
    [[nodiscard]] bool is_active() const noexcept;

    // Drains accumulated bytes since last call and computes per-PID bytes/sec over delta_sec.
    std::unordered_map<uint32_t, ProcessNetworkRate> sample_rates(double delta_sec);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
