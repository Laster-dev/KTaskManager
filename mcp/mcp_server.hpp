#pragma once

#include "ktm/engine.hpp"
#include "ktm/wsl_manager.hpp"
#include "json.hpp"

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace ktm::mcp {

std::optional<ProcessSortColumn> parse_sort_column(std::string_view s) noexcept;

class McpServer {
public:
    explicit McpServer(TaskManagerEngine& engine, uint32_t initial_delta_wait_ms = 250,
                       SnapshotPtr cli_snapshot = {});

    // Processes a single NDJSON line. Returns std::nullopt for notifications (no response).
    std::optional<std::string> handle_line(std::string_view line);

    // Runs the blocking stdio NDJSON loop until EOF.
    int run_stdio(std::FILE* in = stdin, std::FILE* out = stdout);

    [[nodiscard]] bool is_initialized() const noexcept { return initialized_; }

private:
    TaskManagerEngine& engine_;
    WslManager wsl_manager_;
    const SnapshotPtr cli_snapshot_; // Shared by all tools in a single CLI query.
    uint32_t initial_delta_wait_ms_ = 250;
    bool initialized_ = false;
    bool has_warm_delta_ = false;

    SnapshotPtr acquire_snapshot(SampleMask mask, bool force_refresh = false);

    JsonValue handle_initialize(const JsonValue& params);
    JsonValue handle_tools_list();
    JsonValue handle_tools_call(const JsonValue& params);

    JsonValue tool_get_system_summary(const JsonValue& args);
    JsonValue tool_list_processes(const JsonValue& args);
    JsonValue tool_get_process_details(const JsonValue& args);
    JsonValue tool_get_performance(const JsonValue& args);
    JsonValue tool_list_services(const JsonValue& args);
    JsonValue tool_list_startup_apps(const JsonValue& args);
    JsonValue tool_list_connections(const JsonValue& args);
    JsonValue tool_find_file_locking_pids(const JsonValue& args);
    JsonValue tool_terminate_process(const JsonValue& args);
    JsonValue tool_set_process_state(const JsonValue& args);
    JsonValue tool_control_service(const JsonValue& args);
    JsonValue tool_create_memory_dump(const JsonValue& args);
    JsonValue tool_list_app_history(const JsonValue& args);
    JsonValue tool_list_users(const JsonValue& args);
    JsonValue tool_set_process_affinity(const JsonValue& args);
    JsonValue tool_run_new_task(const JsonValue& args);
    JsonValue tool_close_tcp_connection(const JsonValue& args);
    JsonValue tool_purge_memory(const JsonValue& args);
    JsonValue tool_list_wsl_distros(const JsonValue& args);
    JsonValue tool_list_wsl_processes(const JsonValue& args);
    JsonValue tool_control_wsl_process(const JsonValue& args);
    JsonValue tool_control_wsl_vm(const JsonValue& args);
};

} // namespace ktm::mcp
