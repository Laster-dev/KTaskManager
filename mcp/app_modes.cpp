#include "app_modes.hpp"

#include "json.hpp"
#include "mcp_server.hpp"

#include "ktm/controllers.hpp"
#include "ktm/elevated_privilege_launcher.hpp"
#include "ktm/engine.hpp"
#include "ktm/query.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <io.h>
#include <string>
#include <thread>
#include <Windows.h>

namespace ktm::mcp {

namespace {

void ensure_console_attached() noexcept {
    const HANDLE h_out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (h_out == nullptr || h_out == INVALID_HANDLE_VALUE || ::GetFileType(h_out) == FILE_TYPE_UNKNOWN) {
        if (::AttachConsole(ATTACH_PARENT_PROCESS)) {
            std::FILE* dummy = nullptr;
            ::freopen_s(&dummy, "CONOUT$", "w", stdout);
            ::freopen_s(&dummy, "CONOUT$", "w", stderr);
        }
    }
    ::SetConsoleCP(CP_UTF8);
    ::SetConsoleOutputCP(CP_UTF8);
}

std::string format_bytes(uint64_t bytes) {
    char buf[64]{};
    const double kb = static_cast<double>(bytes) / 1024.0;
    const double mb = kb / 1024.0;
    const double gb = mb / 1024.0;
    if (gb >= 1.0) std::snprintf(buf, sizeof(buf), "%.2f GB", gb);
    else if (mb >= 1.0) std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    else if (kb >= 1.0) std::snprintf(buf, sizeof(buf), "%.0f KB", kb);
    else std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    return buf;
}

void print_help() {
    std::printf(
        "KTaskManager - Single-binary GUI, CLI, and non-HTTP stdio MCP Server\n\n"
        "Usage:\n"
        "  KTaskManager.exe                 Launch desktop GUI\n"
        "  KTaskManager.exe --mcp           Run non-HTTP stdio MCP server (JSON-RPC 2.0)\n"
        "  KTaskManager.exe [CLI options]   Run one-shot CLI query/action and exit\n\n"
        "CLI Options:\n"
        "  -h, --help                       Show this help message\n"
        "  --json                           Output machine-readable JSON\n"
        "  --summary                        Show system CPU/Memory/Device summary\n"
        "  --top-processes [N]              Show top N processes (default: 15)\n"
        "  --sort <cpu|memory|disk|net|gpu|pid|name>  Sort column for --top-processes\n"
        "  --search <text>                  Filter processes/services/startup items\n"
        "  --performance                    Show detailed CPU/Memory/Disk/Net/GPU metrics\n"
        "  --services                       Show Windows services\n"
        "  --startup                        Show Windows startup entries\n"
        "  --connections                    Show active TCP/UDP connections\n"
        "  --find-lock <path>               Find PIDs locking a file\n"
        "  --kill <pid>                     Terminate a process by PID\n"
        "  --limit <N>                      Limit returned items (default: 15)\n");
}

int run_mcp_mode() {
    const int fd_in = _fileno(stdin);
    const int fd_out = _fileno(stdout);
    if (fd_in >= 0) _setmode(fd_in, _O_BINARY);
    if (fd_out >= 0) _setmode(fd_out, _O_BINARY);
    ::SetConsoleCP(CP_UTF8);
    ::SetConsoleOutputCP(CP_UTF8);

    ktm::ElevatedPrivilegeLauncher::install();
    ktm::SystemController::enable_debug_privilege();

    ktm::TaskManagerEngine engine;
    engine.set_active_mask(ktm::SampleMask::Processes | ktm::SampleMask::Performance);
    engine.start(ktm::UpdateSpeed::Normal);

    McpServer server(engine);
    const int rc = server.run_stdio(stdin, stdout);

    engine.stop();
    return rc;
}

int call_mcp_tool_cli(McpServer& server, const std::string& tool_name, JsonValue args) {
    JsonValue params = JsonValue::object();
    params.set("name", tool_name);
    params.set("arguments", std::move(args));

    JsonValue req = JsonValue::object();
    req.set("jsonrpc", "2.0");
    req.set("id", 1);
    req.set("method", "tools/call");
    req.set("params", std::move(params));

    auto resp_str = server.handle_line(dump_json(req));
    if (!resp_str) return 1;
    auto resp = parse_json(*resp_str);
    if (!resp) return 1;

    const auto* res = resp->find("result");
    if (!res) {
        std::fprintf(stderr, "%s\n", resp_str->c_str());
        return 1;
    }
    const bool is_err = res->get_bool("isError", false);
    const auto* content = res->find("content");
    if (content && content->is_array() && !content->arr_val.empty()) {
        const std::string text = content->arr_val[0].get_string("text");
        std::printf("%s\n", text.c_str());
    }
    return is_err ? 1 : 0;
}

int run_cli_mode(int argc, char** argv) {
    ensure_console_attached();
    ktm::ElevatedPrivilegeLauncher::install();
    ktm::SystemController::enable_debug_privilege();

    bool want_help = false;
    bool want_json = false;
    bool show_summary = false;
    bool show_top = false;
    bool show_perf = false;
    bool show_services = false;
    bool show_startup = false;
    bool show_connections = false;
    bool has_find_lock = false;
    bool has_kill = false;
    std::string find_lock_path;
    uint32_t kill_pid = 0;
    std::string sort_by = "memory";
    std::string search;
    std::size_t limit = 15;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) {
            want_help = true;
        } else if (std::strcmp(arg, "--json") == 0) {
            want_json = true;
        } else if (std::strcmp(arg, "--cli") == 0) {
            show_summary = true;
        } else if (std::strcmp(arg, "--summary") == 0) {
            show_summary = true;
        } else if (std::strcmp(arg, "--top-processes") == 0) {
            show_top = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                limit = static_cast<std::size_t>(std::strtoul(argv[++i], nullptr, 10));
            }
        } else if (std::strcmp(arg, "--sort") == 0 && i + 1 < argc) {
            sort_by = argv[++i];
        } else if (std::strcmp(arg, "--search") == 0 && i + 1 < argc) {
            search = argv[++i];
        } else if (std::strcmp(arg, "--performance") == 0) {
            show_perf = true;
        } else if (std::strcmp(arg, "--services") == 0) {
            show_services = true;
        } else if (std::strcmp(arg, "--startup") == 0) {
            show_startup = true;
        } else if (std::strcmp(arg, "--connections") == 0) {
            show_connections = true;
        } else if (std::strcmp(arg, "--find-lock") == 0) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Error: --find-lock requires a file path.\n");
                return 2;
            }
            has_find_lock = true;
            find_lock_path = argv[++i];
        } else if (std::strcmp(arg, "--kill") == 0) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Error: --kill requires a positive integer PID.\n");
                return 2;
            }
            const char* raw_pid = argv[++i];
            char* ep = nullptr;
            unsigned long parsed = (raw_pid[0] != '-') ? std::strtoul(raw_pid, &ep, 10) : 0;
            if (!ep || *ep != '\0' || parsed == 0) {
                std::fprintf(stderr, "Error: invalid PID '%s'.\n", raw_pid);
                return 2;
            }
            has_kill = true;
            kill_pid = static_cast<uint32_t>(parsed);
        } else if (std::strcmp(arg, "--limit") == 0 && i + 1 < argc) {
            limit = static_cast<std::size_t>(std::strtoul(argv[++i], nullptr, 10));
        }
    }

    if (want_help) {
        print_help();
        return 0;
    }

    if (!show_summary && !show_top && !show_perf && !show_services &&
        !show_startup && !show_connections && !has_find_lock && !has_kill) {
        show_summary = true;
    }

    if (has_find_lock || has_kill) {
        ktm::TaskManagerEngine engine;
        McpServer server(engine, 0);
        if (has_find_lock) {
            JsonValue args = JsonValue::object();
            args.set("file_path", find_lock_path);
            return call_mcp_tool_cli(server, "find_file_locking_pids", std::move(args));
        }
        JsonValue args = JsonValue::object();
        args.set("pid", kill_pid);
        return call_mcp_tool_cli(server, "terminate_process", std::move(args));
    }

    if (want_json) {
        ktm::TaskManagerEngine engine;
        McpServer server(engine, 250);
        if (show_top) {
            JsonValue args = JsonValue::object();
            args.set("sort_by", sort_by);
            args.set("search", search);
            args.set("limit", static_cast<int64_t>(limit));
            return call_mcp_tool_cli(server, "list_processes", std::move(args));
        }
        if (show_perf) return call_mcp_tool_cli(server, "get_performance", JsonValue::object());
        if (show_services) {
            JsonValue args = JsonValue::object();
            args.set("search", search);
            args.set("limit", static_cast<int64_t>(limit));
            return call_mcp_tool_cli(server, "list_services", std::move(args));
        }
        if (show_startup) {
            JsonValue args = JsonValue::object();
            args.set("search", search);
            return call_mcp_tool_cli(server, "list_startup_apps", std::move(args));
        }
        if (show_connections) {
            JsonValue args = JsonValue::object();
            args.set("limit", static_cast<int64_t>(limit));
            return call_mcp_tool_cli(server, "list_connections", std::move(args));
        }
        return call_mcp_tool_cli(server, "get_system_summary", JsonValue::object());
    }

    ktm::TaskManagerEngine engine;
    ktm::SampleMask mask = ktm::SampleMask::Processes | ktm::SampleMask::Performance;
    if (show_services) mask = mask | ktm::SampleMask::Services;
    if (show_startup) mask = mask | ktm::SampleMask::Startup;
    if (show_connections) mask = mask | ktm::SampleMask::Connections;

    engine.sample_once(mask);
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    auto snap = engine.sample_once(mask);
    if (!snap) {
        std::fprintf(stderr, "Failed to collect system snapshot.\n");
        return 1;
    }

    if (show_summary) {
        const auto& cpu = snap->performance.cpu;
        const auto& mem = snap->performance.memory;
        std::printf("=== KTaskManager Summary ===\n");
        std::printf("Elevated:  %s\n", snap->is_elevated ? "Yes (Admin)" : "No (Standard)");
        std::printf("CPU:       %s (%.1f%% | %.2f GHz | %uC/%uT)\n",
                    cpu.name.c_str(), cpu.total_utilization, cpu.current_speed_ghz,
                    cpu.physical_cores, cpu.logical_processors);
        std::printf("Memory:    %s / %s (%.1f%%)\n",
                    format_bytes(mem.in_use_bytes).c_str(),
                    format_bytes(mem.total_physical_bytes).c_str(),
                    mem.utilization_percent);
        std::printf("Counts:    %zu Processes | %u Threads | %u Handles\n",
                    snap->processes.size(), cpu.thread_count, cpu.handle_count);
    }

    if (show_top) {
        auto col = ktm::ProcessSortColumn::Memory;
        if (sort_by == "cpu") col = ktm::ProcessSortColumn::Cpu;
        else if (sort_by == "disk") col = ktm::ProcessSortColumn::Disk;
        else if (sort_by == "net" || sort_by == "network") col = ktm::ProcessSortColumn::Network;
        else if (sort_by == "gpu") col = ktm::ProcessSortColumn::Gpu;
        else if (sort_by == "pid") col = ktm::ProcessSortColumn::Pid;
        else if (sort_by == "name") col = ktm::ProcessSortColumn::Name;

        auto list = ktm::SnapshotQuery::query_processes(*snap, col, {search, true});
        std::printf("\n=== Top %zu Processes (by %s) ===\n", limit, sort_by.c_str());
        std::printf("%-7s %-28s %6s %10s %10s %6s\n", "PID", "Name", "CPU%", "Memory", "Disk/s", "GPU%");
        std::size_t shown = 0;
        for (const auto* p : list) {
            if (shown >= limit) break;
            if (p->pid == 0) continue;
            std::printf("%-7u %-28.28s %5.1f%% %10s %10s %5.1f%%\n",
                        p->pid, p->name.c_str(), p->cpu_percent,
                        format_bytes(p->private_working_set_bytes).c_str(),
                        format_bytes(static_cast<uint64_t>(p->disk_total_bytes_per_sec)).c_str(),
                        p->gpu_percent);
            ++shown;
        }
    }

    if (show_perf) {
        const auto& perf = snap->performance;
        std::printf("\n=== Performance ===\n");
        std::printf("CPU: %.1f%% (Kernel %.1f%%)\n", perf.cpu.total_utilization, perf.cpu.kernel_utilization);
        for (const auto& d : perf.disks) {
            std::printf("Disk: %-18s | Active %5.1f%% | R:%s/s W:%s/s\n",
                        d.name.c_str(), d.active_time_percent,
                        format_bytes(static_cast<uint64_t>(d.read_bytes_per_sec)).c_str(),
                        format_bytes(static_cast<uint64_t>(d.write_bytes_per_sec)).c_str());
        }
        for (const auto& g : perf.gpus) {
            std::printf("GPU%u: %-30.30s | Util %5.1f%% | VRAM %s / %s\n",
                        g.index, g.name.c_str(), g.overall_utilization,
                        format_bytes(g.dedicated_used_bytes).c_str(),
                        format_bytes(g.dedicated_total_bytes).c_str());
        }
    }

    if (show_services) {
        auto list = ktm::SnapshotQuery::query_services(*snap, ktm::ServiceSortColumn::Name, {search, false});
        std::printf("\n=== Services (first %zu of %zu) ===\n", limit, list.size());
        std::size_t shown = 0;
        for (const auto* s : list) {
            if (shown >= limit) break;
            std::printf("%-28.28s PID=%-6u %s\n", s->name.c_str(), s->pid, s->display_name.c_str());
            ++shown;
        }
    }

    if (show_startup) {
        auto list = ktm::SnapshotQuery::query_startup_apps(*snap, search);
        std::printf("\n=== Startup Apps (%zu) ===\n", list.size());
        for (const auto* s : list) {
            std::printf("%-30.30s [%s] %s\n", s->name.c_str(), s->enabled ? "Enabled" : "Disabled", s->target_path.c_str());
        }
    }

    if (show_connections) {
        std::printf("\n=== Connections (first %zu of %zu) ===\n", limit, snap->connections.size());
        std::size_t shown = 0;
        for (const auto& c : snap->connections) {
            if (shown >= limit) break;
            std::printf("%-5s %-21s:%-5u -> %-21s:%-5u %-11s PID=%u (%s)\n",
                        c.protocol.c_str(), c.local_addr.c_str(), c.local_port,
                        c.remote_addr.c_str(), c.remote_port, c.state.c_str(),
                        c.pid, c.process_name.c_str());
            ++shown;
        }
    }

    return 0;
}

bool is_headless_flag(const char* arg) noexcept {
    if (!arg) return false;
    return std::strcmp(arg, "--mcp") == 0 ||
           std::strcmp(arg, "-h") == 0 ||
           std::strcmp(arg, "--help") == 0 ||
           std::strcmp(arg, "--cli") == 0 ||
           std::strcmp(arg, "--json") == 0 ||
           std::strcmp(arg, "--summary") == 0 ||
           std::strcmp(arg, "--top-processes") == 0 ||
           std::strcmp(arg, "--performance") == 0 ||
           std::strcmp(arg, "--services") == 0 ||
           std::strcmp(arg, "--startup") == 0 ||
           std::strcmp(arg, "--connections") == 0 ||
           std::strcmp(arg, "--find-lock") == 0 ||
           std::strcmp(arg, "--kill") == 0;
}

} // namespace

bool try_handle_headless_args(int argc, char** argv, int& exit_code_out) {
    bool is_mcp = false;
    bool is_cli = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--mcp") == 0) {
            is_mcp = true;
            break;
        }
        if (is_headless_flag(argv[i])) {
            is_cli = true;
        }
    }

    if (is_mcp) {
        exit_code_out = run_mcp_mode();
        return true;
    }
    if (is_cli) {
        exit_code_out = run_cli_mode(argc, argv);
        return true;
    }
    return false;
}

} // namespace ktm::mcp
