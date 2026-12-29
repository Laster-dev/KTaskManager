#include "ktm/engine.hpp"
#include "ktm/cli_options.hpp"
#include "ktm/config.hpp"

#include <algorithm>
#include "ktm/elevated_privilege_launcher.hpp"
#include "ktm/wsl_manager.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <Windows.h>

using namespace ktm;

namespace {

std::string format_bytes(uint64_t bytes) {
    char buf[64]{};
    const double kb = static_cast<double>(bytes) / 1024.0;
    const double mb = kb / 1024.0;
    const double gb = mb / 1024.0;
    if (gb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", gb);
    } else if (mb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    } else if (kb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.0f KB", kb);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

const char* service_state_str(ServiceState st) noexcept {
    switch (st) {
        case ServiceState::Running: return "Running";
        case ServiceState::Stopped: return "Stopped";
        case ServiceState::Paused: return "Paused";
        case ServiceState::StartPending: return "StartPending";
        case ServiceState::StopPending: return "StopPending";
        default: return "Unknown";
    }
}


void print_summary(const SystemSnapshot& s) {
    const auto& cpu = s.performance.cpu;
    const auto& mem = s.performance.memory;
    std::printf("=== KTaskManager Core Summary ===\n");
    std::printf("Elevated:   %s\n", s.is_elevated ? "Yes (Admin)" : "No (Standard)");
    std::printf("CPU:        %s (%.1f%% | %.2f GHz | %uC/%uT | Uptime %llus)\n",
                cpu.name.c_str(), cpu.total_utilization, cpu.current_speed_ghz,
                cpu.physical_cores, cpu.logical_processors,
                static_cast<unsigned long long>(cpu.uptime_seconds));
    std::printf("Memory:     %s / %s (%.1f%% | %u MT/s | %u/%u slots | %s)\n",
                format_bytes(mem.in_use_bytes).c_str(),
                format_bytes(mem.total_physical_bytes).c_str(),
                mem.utilization_percent, mem.speed_mts, mem.slots_used, mem.slots_total,
                mem.form_factor.c_str());
    std::printf("Counts:     %zu Processes (%zu Groups) | %u Threads | %u Handles\n",
                s.processes.size(), s.process_groups.size(), cpu.thread_count, cpu.handle_count);
    std::printf("Devices:    %zu Disks | %zu Network Adapters | %zu GPUs\n",
                s.performance.disks.size(), s.performance.networks.size(), s.performance.gpus.size());
    std::printf("Tabs:       %zu Services | %zu Startup Apps | %zu Users | %zu App History\n",
                s.services.size(), s.startup_apps.size(), s.users.size(), s.app_history.size());
}

void print_top_processes(const SystemSnapshot& s, std::size_t limit) {
    auto list = SnapshotQuery::query_processes(s, ProcessSortColumn::Memory, {"", true});
    std::printf("\n=== Top %zu Processes (by Memory) ===\n", limit);
    std::printf("%-7s %-28s %6s %10s %10s %6s %7s\n",
                "PID", "Name", "CPU%", "Memory", "Disk/s", "GPU%", "Threads");
    std::size_t shown = 0;
    for (const auto* p : list) {
        if (shown >= limit) break;
        if (p->pid == 0) continue;
        std::printf("%-7u %-28.28s %5.1f%% %10s %10s %5.1f%% %7u\n",
                    p->pid, p->name.c_str(), p->cpu_percent,
                    format_bytes(p->private_working_set_bytes).c_str(),
                    format_bytes(static_cast<uint64_t>(p->disk_total_bytes_per_sec)).c_str(),
                    p->gpu_percent, p->thread_count);
        ++shown;
    }
}

void print_performance(const SystemSnapshot& s) {
    const auto& perf = s.performance;
    std::printf("\n=== Performance Details ===\n");
    std::printf("CPU: %s | Total %.1f%% (Kernel %.1f%%) | L1=%s L2=%s L3=%s\n",
                perf.cpu.name.c_str(), perf.cpu.total_utilization, perf.cpu.kernel_utilization,
                format_bytes(perf.cpu.l1_cache_bytes).c_str(),
                format_bytes(perf.cpu.l2_cache_bytes).c_str(),
                format_bytes(perf.cpu.l3_cache_bytes).c_str());

    for (const auto& d : perf.disks) {
        std::printf("Disk: %-18s | %-28.28s | %-15s | %10s | PF:%s | Active %5.1f%% | R:%s/s W:%s/s\n",
                    d.name.c_str(), d.model.c_str(), disk_media_bus_label(d).c_str(),
                    format_bytes(d.capacity_bytes).c_str(), d.has_page_file ? "Y" : "N",
                    d.active_time_percent,
                    format_bytes(static_cast<uint64_t>(d.read_bytes_per_sec)).c_str(),
                    format_bytes(static_cast<uint64_t>(d.write_bytes_per_sec)).c_str());
    }
    for (const auto& n : perf.networks) {
        std::printf("Net:  %-14.14s | %-8s | %-15s | %s | SSID:%-12.12s (%u%%) | S:%.1f R:%.1f Kbps\n",
                    n.name.c_str(), n.connection_type.c_str(), n.ipv4_address.c_str(),
                    n.connected ? "Up  " : "Down", n.ssid.c_str(), n.signal_strength,
                    n.send_bps / 1000.0, n.recv_bps / 1000.0);
    }
    for (const auto& g : perf.gpus) {
        std::printf("GPU%u: %-32.32s | Drv %-16s | Util %5.1f%% | VRAM %s / %s\n",
                    g.index, g.name.c_str(), g.driver_version.c_str(), g.overall_utilization,
                    format_bytes(g.dedicated_used_bytes).c_str(),
                    format_bytes(g.dedicated_total_bytes).c_str());
    }
    for (const auto& n : perf.npus) {
        std::printf("NPU%u: %-32.32s | Drv %-16s | Util %5.1f%% | Shared %s / %s\n",
                    n.index, n.name.c_str(), n.driver_version.c_str(), n.overall_utilization,
                    format_bytes(n.shared_used_bytes).c_str(),
                    format_bytes(n.shared_total_bytes).c_str());
    }
    if (perf.bluetooth.present) {
        const auto& bt = perf.bluetooth;
        std::printf("BT:   %-24.24s | %s | %-12s | %u connected / %u paired\n",
                    bt.radio_name.c_str(), bt.radio_address.c_str(), bt.manufacturer.c_str(),
                    bt.connected_count, bt.paired_count);
        for (const auto& d : bt.devices) {
            if (d.battery_percent >= 0) {
                std::printf("  - %-28.28s | %-10s | %s | %-12s | Bat %d%%\n",
                            d.name.c_str(), d.category.c_str(), d.address.c_str(),
                            d.connected ? "Connected" : "Disconnected", d.battery_percent);
            } else {
                std::printf("  - %-28.28s | %-10s | %s | %-12s\n",
                            d.name.c_str(), d.category.c_str(), d.address.c_str(),
                            d.connected ? "Connected" : "Disconnected");
            }
        }
    }
}

void print_services(const SystemSnapshot& s, std::size_t limit) {
    std::printf("\n=== Services (first %zu of %zu) ===\n", limit, s.services.size());
    std::printf("%-24s %-8s %-10s %-18s %s\n", "Name", "PID", "Status", "Group", "Description");
    std::size_t shown = 0;
    for (const auto& svc : s.services) {
        if (shown >= limit) break;
        std::printf("%-24.24s %-8u %-10s %-18.18s %.40s\n",
                    svc.name.c_str(), svc.pid, service_state_str(svc.state),
                    svc.group.c_str(), svc.description.c_str());
        ++shown;
    }
}

void print_startup(const SystemSnapshot& s, std::size_t limit) {
    const auto count = std::min(limit, s.startup_apps.size());
    std::printf("\n=== Startup Apps (%zu) ===\n", count);
    std::printf("%-30s %-10s %-24s %s\n", "Name", "Status", "Publisher", "Target");
    for (std::size_t i = 0; i < count; ++i) {
        const auto& item = s.startup_apps[i];
        std::printf("%-30.30s %-10s %-24.24s %.50s\n",
                    item.name.c_str(), item.enabled ? "Enabled" : "Disabled",
                    item.publisher.c_str(), item.target_path.c_str());
    }
}

void print_app_history(const SystemSnapshot& s, std::size_t limit) {
    std::printf("\n=== App History (SRUM=%s | %s | total=%zu) ===\n",
                s.srum_loaded ? "Yes" : "No", s.srum_status.c_str(), s.app_history.size());
    std::printf("%-30s %-12s %-12s %-5s\n", "Name", "CPU Time", "Network", "Pkg");
    std::size_t shown = 0;
    for (const auto& e : s.app_history) {
        if (shown >= limit) break;
        const uint64_t sec = e.cpu_time_ms / 1000ULL;
        char tbuf[32]{};
        std::snprintf(tbuf, sizeof(tbuf), "%llu:%02llu:%02llu",
                      static_cast<unsigned long long>(sec / 3600ULL),
                      static_cast<unsigned long long>((sec % 3600ULL) / 60ULL),
                      static_cast<unsigned long long>(sec % 60ULL));
        std::printf("%-30.30s %-12s %-12s %-5s\n",
                    e.app_name.c_str(), tbuf, format_bytes(e.network_bytes).c_str(),
                    e.is_packaged ? "UWP" : "Win32");
        ++shown;
    }
}

} // namespace

int main(int argc, char** argv) {
    // Clean bootstrap child: run the CMSTPLUA elevation before any other work.
    if (ktm::ElevatedPrivilegeLauncher::handle_bootstrap(argc, argv)) {
        return 0;
    }
    // Elevated SYSTEM / TrustedInstaller relay entry point.
    if (ktm::ElevatedPrivilegeLauncher::handle_elevated_helper(argc, argv)) {
        return 0;
    }
    ktm::ElevatedPrivilegeLauncher::install();

    ::SetConsoleOutputCP(CP_UTF8);

    bool show_summary = false;
    bool show_top = false;
    bool show_perf = false;
    bool show_services = false;
    bool show_startup = false;
    bool show_app_history = false;
    bool show_wsl = false;
    uint32_t limit = 15;

    if (argc <= 1) {
        show_summary = true;
        show_top = true;
        show_perf = true;
    } else {
        for (int i = 1; i < argc; ++i) {
            if (std::strcmp(argv[i], "--summary") == 0) {
                show_summary = true;
            } else if (std::strcmp(argv[i], "--top-processes") == 0) {
                show_top = true;
                if (i + 1 < argc && argv[i + 1][0] != '-' && !parse_positive_count(argv[++i], limit)) {
                    std::fprintf(stderr, "Expected a positive integer after --top-processes.\n");
                    return 2;
                }
            } else if (std::strcmp(argv[i], "--performance") == 0) {
                show_perf = true;
            } else if (std::strcmp(argv[i], "--services") == 0) {
                show_services = true;
            } else if (std::strcmp(argv[i], "--startup") == 0) {
                show_startup = true;
            } else if (std::strcmp(argv[i], "--app-history") == 0) {
                show_app_history = true;
            } else if (std::strcmp(argv[i], "--wsl") == 0) {
                show_wsl = true;
            } else if (std::strcmp(argv[i], "--limit") == 0) {
                if (i + 1 >= argc || !parse_positive_count(argv[++i], limit)) {
                    std::fprintf(stderr, "Expected a positive integer after --limit.\n");
                    return 2;
                }
            } else {
                std::fprintf(stderr, "Unknown option or missing argument.\n");
                return 2;
            }
        }
    }

    TaskManagerEngine engine;
    engine.set_app_history_reset_time_ft(AppConfig::load().app_history_reset_time_ft);
    engine.sample_once();
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    auto snap = engine.sample_once();
    if (!snap) {
        std::fprintf(stderr, "Failed to collect system snapshot.\n");
        return 1;
    }

    if (show_summary) print_summary(*snap);
    if (show_top) print_top_processes(*snap, limit);
    if (show_perf) print_performance(*snap);
    if (show_services) print_services(*snap, limit);
    if (show_startup) print_startup(*snap, limit);
    if (show_app_history) print_app_history(*snap, limit);

    if (show_wsl) {
        bool has_vmmem = false;
        uint64_t vmmem_ws = 0;
        for (const auto& p : snap->processes) {
            std::string ln = p.name;
            for (char& ch : ln) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            if (ln == "vmmem" || ln == "vmmem.exe" || ln == "vmmemwsl" || ln == "vmmemwsl.exe") {
                has_vmmem = true;
                vmmem_ws += p.working_set_bytes;
            }
        }
        auto probe = ktm::WslManager::probe_wsl2_status(has_vmmem);
        std::printf("\n=== WSL2 Probe ===\n");
        std::printf("Elevated: %s | has_vmmem: %s (%s) | has_wsl2: %s | wsl2_running: %s | distros: %zu\n",
                    snap->is_elevated ? "Yes" : "No",
                    has_vmmem ? "Yes" : "No", format_bytes(vmmem_ws).c_str(),
                    probe.has_wsl2_installed ? "Yes" : "No",
                    probe.wsl2_running ? "Yes" : "No",
                    probe.distros.size());
        for (const auto& d : probe.distros) {
            std::printf("  - %s (v%d, flavor=%s, running=%s)\n",
                        d.name.c_str(), d.version, d.flavor.c_str(), d.is_running ? "Yes" : "No");
        }
        ktm::WslManager wsl;
        auto ws = wsl.collect_snapshot(vmmem_ws, probe.distros);
        std::printf("AF_HYPERV connected: %s | err='%s' | procs=%zu | cpu=%.1f%% | mem=%s/%s\n",
                    ws.hvsocket_connected ? "Yes" : "No",
                    ws.error_message.c_str(),
                    ws.processes.size(),
                    ws.cpu_percent,
                    format_bytes(ws.mem_used_bytes).c_str(),
                    format_bytes(ws.mem_total_bytes).c_str());
        for (size_t i = 0; i < ws.processes.size() && i < 15; ++i) {
            const auto& wp = ws.processes[i];
            std::printf("  [%5u] %-16s %-16s %5.1f%% %8s  %s\n",
                        wp.pid, wp.distro.c_str(), wp.comm.c_str(),
                        wp.cpu_percent, format_bytes(wp.rss_bytes).c_str(), wp.cmdline.c_str());
        }
    }

    return 0;
}
