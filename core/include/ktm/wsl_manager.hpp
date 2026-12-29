#pragma once

#include "ktm/models.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ktm {

struct WslDistroInfo {
    std::string name;
    std::string flavor;
    int version = 2;
    bool is_running = false;
    bool is_default = false;
};

struct WslProcessInfo {
    uint32_t pid = 0;
    uint32_t ppid = 0;
    int32_t pgid = 0;
    uint32_t uid = 0;
    char state = 'S';
    uint32_t threads = 1;
    uint64_t cpu_ticks = 0;
    double cpu_percent = 0.0;
    uint64_t rss_bytes = 0;
    uint64_t vsize_bytes = 0;
    uint64_t io_read_bytes = 0;
    uint64_t io_write_bytes = 0;
    double io_read_bps = 0.0;
    double io_write_bps = 0.0;
    uint64_t mnt_ns = 0;
    std::string distro;
    std::string comm;
    std::string username;
    std::string cmdline;
};

struct WslSnapshot {
    bool wsl2_running = false;
    bool hvsocket_connected = false;
    bool requires_elevation = false;
    std::string error_message;

    uint64_t vmmem_working_set_bytes = 0;
    uint64_t mem_total_bytes = 0;
    uint64_t mem_available_bytes = 0;
    uint64_t mem_used_bytes = 0;
    uint64_t mem_cache_bytes = 0;
    uint64_t swap_total_bytes = 0;
    uint64_t swap_used_bytes = 0;

    double cpu_percent = 0.0;
    uint32_t ncpu = 0;

    std::vector<WslDistroInfo> distros;
    std::vector<WslProcessInfo> processes;
};

struct WslProbeResult {
    bool has_wsl2_installed = false;
    bool wsl2_running = false;
    std::vector<WslDistroInfo> distros;
};

class WslManager {
public:
    WslManager();
    ~WslManager();

    WslManager(const WslManager&) = delete;
    WslManager& operator=(const WslManager&) = delete;

    // Non-intrusive probe: reads HKCU\...\Lxss + checks vmmem/vmmemWSL process.
    // Only invokes `wsl.exe --list --running --quiet` when vmmem is active.
    // Never wakes stopped distros.
    static WslProbeResult probe_wsl2_status(bool has_vmmem_process);

    // Collect full VM snapshot via AF_HYPERV (admin only).
    WslSnapshot collect_snapshot(uint64_t host_vmmem_bytes, const std::vector<WslDistroInfo>& known_distros);

    // Pre-warm AF_HYPERV connection / agent asynchronously when WSL 2 boots.
    void prewarm();

    // UI refreshes must not wait for agent deployment or a pending snapshot.
    // A busy connection can be retried on the next refresh.
    bool try_disconnect();

    // Wait for any in-flight operation and close the connection.
    void disconnect();

    // Send POSIX signal to a process or process tree inside WSL2 VM.
    // Common signals: SIGTERM (15), SIGKILL (9), SIGSTOP (19), SIGCONT (18).
    Status send_signal(uint32_t pid, int sig, bool tree = false);

    // Flush Linux page cache / slab inside WSL2 VM (`sync; echo 3 > /proc/sys/vm/drop_caches`)
    Status drop_caches();

    static Status terminate_distro(const std::string& distro);
    static Status shutdown_all();
    static Status open_distro_terminal(const std::string& distro);

private:
    friend struct WslManagerTestAccess;
    static std::wstring agent_launch_args(const std::wstring& wsl_path, const std::wstring& tag);
    bool ensure_connected(std::string& err_out);
    bool deploy_and_start_agent(std::string& err_out);
    void disconnect_locked();
    std::string send_command_locked(const std::string& cmd, bool multiline);

    std::mutex mu_;
    std::atomic<uintptr_t> sock_{static_cast<uintptr_t>(~0ULL)};
    uint64_t prev_total_cpu_ticks_ = 0;
    uint64_t prev_idle_cpu_ticks_ = 0;
    std::chrono::steady_clock::time_point prev_snap_time_{};
    std::unordered_map<uint32_t, uint64_t> prev_proc_ticks_;
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> prev_proc_io_;
};

} // namespace ktm
