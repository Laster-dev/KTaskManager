#include "mcp_server.hpp"

#include "ktm/controllers.hpp"
#include "ktm/query.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <thread>

#ifndef KTM_APP_VERSION
#define KTM_APP_VERSION "0.5.0"
#endif

namespace ktm::mcp {

namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

const char* error_code_str(ErrorCode c) noexcept {
    switch (c) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::AccessDenied: return "AccessDenied";
        case ErrorCode::NotFound: return "NotFound";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::NotSupported: return "NotSupported";
        case ErrorCode::SystemError: return "SystemError";
        case ErrorCode::Timeout: return "Timeout";
        case ErrorCode::AlreadyExists: return "AlreadyExists";
        case ErrorCode::InvalidState: return "InvalidState";
    }
    return "Unknown";
}

const char* process_category_str(ProcessCategory c) noexcept {
    switch (c) {
        case ProcessCategory::App: return "app";
        case ProcessCategory::Background: return "background";
        case ProcessCategory::Windows: return "windows";
    }
    return "background";
}

const char* process_status_str(ProcessStatus s) noexcept {
    switch (s) {
        case ProcessStatus::Running: return "running";
        case ProcessStatus::Suspended: return "suspended";
        case ProcessStatus::NotResponding: return "not_responding";
    }
    return "running";
}

const char* process_priority_str(ProcessPriority p) noexcept {
    switch (p) {
        case ProcessPriority::Idle: return "idle";
        case ProcessPriority::BelowNormal: return "below_normal";
        case ProcessPriority::Normal: return "normal";
        case ProcessPriority::AboveNormal: return "above_normal";
        case ProcessPriority::High: return "high";
        case ProcessPriority::Realtime: return "realtime";
        case ProcessPriority::Unknown: return "unknown";
    }
    return "unknown";
}

const char* process_arch_str(ProcessArchitecture a) noexcept {
    switch (a) {
        case ProcessArchitecture::X86: return "x86";
        case ProcessArchitecture::X64: return "x64";
        case ProcessArchitecture::Arm64: return "arm64";
        case ProcessArchitecture::Unknown: return "unknown";
    }
    return "unknown";
}

const char* integrity_str(IntegrityLevel i) noexcept {
    switch (i) {
        case IntegrityLevel::Untrusted: return "untrusted";
        case IntegrityLevel::Low: return "low";
        case IntegrityLevel::Medium: return "medium";
        case IntegrityLevel::High: return "high";
        case IntegrityLevel::System: return "system";
        case IntegrityLevel::Unknown: return "unknown";
    }
    return "unknown";
}

const char* service_state_str(ServiceState st) noexcept {
    switch (st) {
        case ServiceState::Running: return "running";
        case ServiceState::Stopped: return "stopped";
        case ServiceState::Paused: return "paused";
        case ServiceState::StartPending: return "start_pending";
        case ServiceState::StopPending: return "stop_pending";
        case ServiceState::ContinuePending: return "continue_pending";
        case ServiceState::PausePending: return "pause_pending";
        case ServiceState::Unknown: return "unknown";
    }
    return "unknown";
}

const char* media_type_str(DiskMediaType t) noexcept {
    switch (t) {
        case DiskMediaType::NVMe: return "NVMe";
        case DiskMediaType::SSD: return "SSD";
        case DiskMediaType::HDD: return "HDD";
        case DiskMediaType::Removable: return "Removable";
        case DiskMediaType::RemovableUSB: return "RemovableUSB";
        case DiskMediaType::RemovableSD: return "RemovableSD";
        case DiskMediaType::RemovableMMC: return "RemovableMMC";
        case DiskMediaType::Virtual: return "Virtual";
        case DiskMediaType::Unknown: return "Unknown";
    }
    return "Unknown";
}

std::optional<ProcessSortColumn> parse_sort_column(std::string_view s) noexcept {
    const std::string lower = to_lower_ascii(s);
    if (lower.empty() || lower == "cpu") return ProcessSortColumn::Cpu;
    if (lower == "memory" || lower == "mem") return ProcessSortColumn::Memory;
    if (lower == "disk") return ProcessSortColumn::Disk;
    if (lower == "network" || lower == "net") return ProcessSortColumn::Network;
    if (lower == "gpu") return ProcessSortColumn::Gpu;
    if (lower == "pid") return ProcessSortColumn::Pid;
    if (lower == "name") return ProcessSortColumn::Name;
    if (lower == "threads") return ProcessSortColumn::Threads;
    if (lower == "handles") return ProcessSortColumn::Handles;
    if (lower == "status") return ProcessSortColumn::Status;
    if (lower == "user" || lower == "user_name") return ProcessSortColumn::UserName;
    return std::nullopt;
}

std::optional<ProcessPriority> parse_priority(std::string_view s) noexcept {
    const std::string lower = to_lower_ascii(s);
    if (lower == "idle") return ProcessPriority::Idle;
    if (lower == "below_normal") return ProcessPriority::BelowNormal;
    if (lower == "normal") return ProcessPriority::Normal;
    if (lower == "above_normal") return ProcessPriority::AboveNormal;
    if (lower == "high") return ProcessPriority::High;
    if (lower == "realtime") return ProcessPriority::Realtime;
    return std::nullopt;
}

JsonValue make_rpc_result(const JsonValue& id, JsonValue result) {
    JsonValue resp = JsonValue::object();
    resp.set("jsonrpc", "2.0");
    resp.set("id", id);
    resp.set("result", std::move(result));
    return resp;
}

JsonValue make_rpc_error(const JsonValue& id, int code, std::string message) {
    JsonValue err = JsonValue::object();
    err.set("code", code);
    err.set("message", std::move(message));

    JsonValue resp = JsonValue::object();
    resp.set("jsonrpc", "2.0");
    resp.set("id", id);
    resp.set("error", std::move(err));
    return resp;
}

JsonValue make_tool_text(std::string text, bool is_error = false) {
    JsonValue item = JsonValue::object();
    item.set("type", "text");
    item.set("text", std::move(text));

    JsonValue content = JsonValue::array();
    content.push_back(std::move(item));

    JsonValue res = JsonValue::object();
    res.set("content", std::move(content));
    res.set("isError", is_error);
    return res;
}

JsonValue make_tool_json(const JsonValue& payload, bool is_error = false) {
    return make_tool_text(dump_json(payload), is_error);
}

JsonValue make_status_tool_result(const Status& st, std::string action, JsonValue extra = JsonValue::object()) {
    extra.set("ok", st.ok());
    extra.set("action", std::move(action));
    extra.set("code", error_code_str(st.code));
    if (st.win32_error != 0) {
        extra.set("win32_error", st.win32_error);
    }
    if (!st.message.empty()) {
        extra.set("message", st.message);
    }
    return make_tool_json(extra, !st.ok());
}

JsonValue make_prop(std::string type, std::string description) {
    JsonValue p = JsonValue::object();
    p.set("type", std::move(type));
    p.set("description", std::move(description));
    return p;
}

JsonValue make_enum_prop(std::string type, std::string description, std::initializer_list<const char*> values) {
    JsonValue p = make_prop(std::move(type), std::move(description));
    JsonValue arr = JsonValue::array();
    for (const char* v : values) {
        arr.push_back(v);
    }
    p.set("enum", std::move(arr));
    return p;
}

JsonValue make_tool_def(std::string name,
                        std::string description,
                        JsonValue properties,
                        std::initializer_list<const char*> required,
                        bool read_only,
                        bool destructive = false) {
    JsonValue schema = JsonValue::object();
    schema.set("type", "object");
    schema.set("properties", std::move(properties));
    if (required.size() > 0) {
        JsonValue req = JsonValue::array();
        for (const char* r : required) {
            req.push_back(r);
        }
        schema.set("required", std::move(req));
    }

    JsonValue annotations = JsonValue::object();
    annotations.set("readOnlyHint", read_only);
    annotations.set("destructiveHint", destructive);

    JsonValue tool = JsonValue::object();
    tool.set("name", std::move(name));
    tool.set("description", std::move(description));
    tool.set("inputSchema", std::move(schema));
    tool.set("annotations", std::move(annotations));
    return tool;
}

JsonValue process_summary_to_json(const ProcessInfo& p, bool include_windows) {
    JsonValue obj = JsonValue::object();
    obj.set("pid", p.pid);
    obj.set("parent_pid", p.parent_pid);
    obj.set("name", p.name);
    if (!p.display_name.empty()) obj.set("display_name", p.display_name);
    if (!p.user_name.empty()) obj.set("user_name", p.user_name);
    obj.set("category", process_category_str(p.category));
    obj.set("status", process_status_str(p.status));
    obj.set("cpu_percent", p.cpu_percent);
    obj.set("memory_bytes", p.private_working_set_bytes);
    obj.set("working_set_bytes", p.working_set_bytes);
    obj.set("disk_bytes_per_sec", p.disk_total_bytes_per_sec);
    obj.set("network_bytes_per_sec", p.network_bytes_per_sec);
    obj.set("gpu_percent", p.gpu_percent);
    obj.set("threads", p.thread_count);
    obj.set("handles", p.handle_count);
    obj.set("elevated", p.is_elevated);
    obj.set("efficiency_mode", p.is_efficiency_mode);
    if (include_windows && !p.windows.empty()) {
        JsonValue wins = JsonValue::array();
        for (const auto& w : p.windows) {
            JsonValue wobj = JsonValue::object();
            wobj.set("hwnd", w.hwnd);
            wobj.set("title", w.title);
            wobj.set("responding", w.is_responding);
            wins.push_back(std::move(wobj));
        }
        obj.set("windows", std::move(wins));
    }
    return obj;
}

} // namespace

McpServer::McpServer(TaskManagerEngine& engine, uint32_t initial_delta_wait_ms)
    : engine_(engine), initial_delta_wait_ms_(initial_delta_wait_ms) {}

SnapshotPtr McpServer::acquire_snapshot(SampleMask mask, bool force_refresh) {
    if (!force_refresh) {
        if (auto snap = engine_.latest_snapshot()) {
            const uint32_t bg_mask = static_cast<uint32_t>(SampleMask::Processes | SampleMask::Performance);
            if (engine_.is_running() && (static_cast<uint32_t>(mask) & ~bg_mask) == 0) {
                return snap;
            }
        }
    }

    auto snap = engine_.sample_once(mask);
    if (!has_warm_delta_) {
        has_warm_delta_ = true;
        if (initial_delta_wait_ms_ > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(initial_delta_wait_ms_));
            snap = engine_.sample_once(mask);
        }
    }
    return snap;
}

std::optional<std::string> McpServer::handle_line(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '\t')) {
        line.remove_suffix(1);
    }
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    if (line.empty()) {
        return std::nullopt;
    }

    std::string parse_err;
    auto parsed = parse_json(line, &parse_err);
    if (!parsed || !parsed->is_object()) {
        return dump_json(make_rpc_error(JsonValue(nullptr), -32700,
                                        parse_err.empty() ? "Invalid JSON" : parse_err));
    }

    const JsonValue& req = *parsed;
    const JsonValue* id_ptr = req.find("id");
    const bool has_id = (id_ptr != nullptr);
    const JsonValue id = has_id ? *id_ptr : JsonValue(nullptr);

    const std::string method = req.get_string("method");
    if (method.empty()) {
        if (!has_id) return std::nullopt;
        return dump_json(make_rpc_error(id, -32600, "Invalid Request: missing 'method'"));
    }

    // Notifications (no id) must not produce a JSON-RPC response.
    if (!has_id || method.rfind("notifications/", 0) == 0) {
        if (method == "notifications/initialized") {
            initialized_ = true;
        }
        return std::nullopt;
    }

    JsonValue params = JsonValue::object();
    if (const auto* p = req.find("params"); p && p->is_object()) {
        params = *p;
    }

    if (method == "initialize") {
        return dump_json(make_rpc_result(id, handle_initialize(params)));
    }
    if (method == "ping") {
        return dump_json(make_rpc_result(id, JsonValue::object()));
    }
    if (method == "tools/list") {
        return dump_json(make_rpc_result(id, handle_tools_list()));
    }
    if (method == "tools/call") {
        return dump_json(make_rpc_result(id, handle_tools_call(params)));
    }

    return dump_json(make_rpc_error(id, -32601, "Method not found: " + method));
}

int McpServer::run_stdio(std::FILE* in, std::FILE* out) {
    static constexpr std::size_t kMaxLineBytes = 4 * 1024 * 1024;
    std::string line;
    bool overflowed = false;
    int ch = 0;
    while ((ch = std::fgetc(in)) != EOF) {
        if (ch == '\n') {
            if (!overflowed && !line.empty()) {
                if (auto resp = handle_line(line)) {
                    std::fwrite(resp->data(), 1, resp->size(), out);
                    std::fputc('\n', out);
                    std::fflush(out);
                }
            }
            line.clear();
            overflowed = false;
        } else if (!overflowed) {
            if (line.size() < kMaxLineBytes) {
                line.push_back(static_cast<char>(ch));
            } else {
                overflowed = true;
                line.clear();
            }
        }
    }
    if (!overflowed && !line.empty()) {
        if (auto resp = handle_line(line)) {
            std::fwrite(resp->data(), 1, resp->size(), out);
            std::fputc('\n', out);
            std::fflush(out);
        }
    }
    return 0;
}

JsonValue McpServer::handle_initialize(const JsonValue& params) {
    initialized_ = true;

    std::string client_proto = params.get_string("protocolVersion", "2024-11-05");
    std::string negotiated = "2024-11-05";
    if (client_proto == "2024-11-05" || client_proto == "2025-03-26" || client_proto == "2025-06-18") {
        negotiated = client_proto;
    }

    JsonValue tools_cap = JsonValue::object();
    tools_cap.set("listChanged", false);

    JsonValue caps = JsonValue::object();
    caps.set("tools", std::move(tools_cap));

    JsonValue info = JsonValue::object();
    info.set("name", "ktaskmanager-mcp");
    info.set("version", KTM_APP_VERSION);

    JsonValue res = JsonValue::object();
    res.set("protocolVersion", std::move(negotiated));
    res.set("capabilities", std::move(caps));
    res.set("serverInfo", std::move(info));
    return res;
}

JsonValue McpServer::handle_tools_list() {
    JsonValue tools = JsonValue::array();

    {
        JsonValue props = JsonValue::object();
        props.set("refresh", make_prop("boolean", "Force an immediate fresh sample instead of reusing the latest background snapshot."));
        tools.push_back(make_tool_def(
            "get_system_summary",
            "Get a high-level summary of Windows CPU, memory, disks, networks, GPUs, process/thread/handle counts, and elevation status.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("sort_by", make_enum_prop("string", "Sort column (default: cpu).",
            {"cpu", "memory", "disk", "network", "gpu", "pid", "name", "threads", "handles"}));
        props.set("descending", make_prop("boolean", "Sort descending (default: true)."));
        props.set("search", make_prop("string", "Case-insensitive filter on process name, display name, or PID."));
        props.set("limit", make_prop("integer", "Maximum number of processes to return (default: 30, max: 200)."));
        props.set("include_windows", make_prop("boolean", "Include visible top-level window titles for each process."));
        tools.push_back(make_tool_def(
            "list_processes",
            "List and filter running Windows processes sorted by CPU, memory, disk, network, GPU, PID, or name.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target process ID (PID)."));
        props.set("include_wait_chain", make_prop("boolean", "Run Windows Wait Chain Traversal (WCT) to inspect thread deadlocks/waits."));
        tools.push_back(make_tool_def(
            "get_process_details",
            "Get detailed information for a specific PID including image path, command line, user, integrity level, memory breakdown, I/O counters, GPU usage, and optional wait chain.",
            std::move(props), {"pid"}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("refresh", make_prop("boolean", "Force an immediate fresh sample."));
        tools.push_back(make_tool_def(
            "get_performance",
            "Get detailed hardware performance metrics: CPU (per-core, caches, frequency, power), Memory (commit, pools, speed, slots), Disks, Network adapters, GPUs, and Battery.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("search", make_prop("string", "Filter by service name, display name, description, or group."));
        props.set("state", make_enum_prop("string", "Filter by service state (default: all).",
            {"all", "running", "stopped", "paused"}));
        props.set("limit", make_prop("integer", "Maximum number of services to return (default: 50, max: 300)."));
        tools.push_back(make_tool_def(
            "list_services",
            "List Windows services with PID, state, svchost group, and description.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("search", make_prop("string", "Filter startup items by name, publisher, command, or location."));
        tools.push_back(make_tool_def(
            "list_startup_apps",
            "List Windows startup entries (Registry Run, Startup folders, Scheduled Tasks, UWP startup apps, etc.).",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Optional PID filter."));
        props.set("protocol", make_enum_prop("string", "Optional protocol filter.",
            {"all", "tcp", "tcpv6", "udp", "udpv6"}));
        props.set("limit", make_prop("integer", "Maximum number of connections to return (default: 100, max: 500)."));
        tools.push_back(make_tool_def(
            "list_connections",
            "List active TCP/UDP network connections and their owning processes.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("file_path", make_prop("string", "Full path to the locked file or executable/DLL."));
        tools.push_back(make_tool_def(
            "find_file_locking_pids",
            "Find which process IDs (PIDs) currently hold a lock on a specific file via Windows Restart Manager.",
            std::move(props), {"file_path"}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target process ID (PID) to terminate."));
        props.set("tree", make_prop("boolean", "If true, terminate the entire process tree (default: false)."));
        tools.push_back(make_tool_def(
            "terminate_process",
            "Terminate a Windows process (or its entire process tree) by PID.",
            std::move(props), {"pid"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target process ID (PID)."));
        props.set("action", make_enum_prop("string", "Control action to apply.",
            {"suspend", "resume", "restart", "set_priority", "set_efficiency_mode"}));
        props.set("priority", make_enum_prop("string", "Required when action is 'set_priority'.",
            {"idle", "below_normal", "normal", "above_normal", "high", "realtime"}));
        props.set("enable", make_prop("boolean", "Required when action is 'set_efficiency_mode' (EcoQoS)."));
        tools.push_back(make_tool_def(
            "set_process_state",
            "Suspend, resume, restart, change priority, or toggle Efficiency Mode (EcoQoS) on a process.",
            std::move(props), {"pid", "action"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("service_name", make_prop("string", "Windows service name (e.g. 'Spooler')."));
        props.set("action", make_enum_prop("string", "Service control action.",
            {"start", "stop", "restart"}));
        tools.push_back(make_tool_def(
            "control_service",
            "Start, stop, or restart a Windows service.",
            std::move(props), {"service_name", "action"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target process ID (PID)."));
        props.set("output_path", make_prop("string", "Destination .dmp file path."));
        props.set("full_memory", make_prop("boolean", "Capture full memory dump if true, or minidump if false (default: false)."));
        tools.push_back(make_tool_def(
            "create_memory_dump",
            "Write a MiniDump (.dmp) file for a running process for crash/hang diagnostics.",
            std::move(props), {"pid", "output_path"}, false, false));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("search", make_prop("string", "Case-insensitive filter on app name or package."));
        props.set("limit", make_prop("integer", "Maximum entries to return (default: 50, max: 300)."));
        tools.push_back(make_tool_def(
            "list_app_history",
            "List Windows App History metrics (CPU time, network usage, UWP/Win32 classification) from SRUM.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        tools.push_back(make_tool_def(
            "list_users",
            "List active Windows user sessions with per-user process counts and CPU/memory/disk/network totals.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target process ID (PID)."));
        props.set("affinity_mask", make_prop("integer", "Bitmask of allowed logical processors (e.g. 15 for cores 0-3)."));
        tools.push_back(make_tool_def(
            "set_process_affinity",
            "Set CPU processor affinity bitmask for a running Windows process.",
            std::move(props), {"pid", "affinity_mask"}, false, false));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("file", make_prop("string", "Executable path or shell command to launch."));
        props.set("args", make_prop("string", "Optional command-line arguments."));
        props.set("run_as_admin", make_prop("boolean", "Run elevated as Administrator if true (default: false)."));
        tools.push_back(make_tool_def(
            "run_new_task",
            "Launch a new program or command (equivalent to Task Manager 'Run new task').",
            std::move(props), {"file"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("local_addr", make_prop("string", "Local IPv4 address (e.g. '192.168.1.10')."));
        props.set("local_port", make_prop("integer", "Local TCP port."));
        props.set("remote_addr", make_prop("string", "Remote IPv4 address."));
        props.set("remote_port", make_prop("integer", "Remote TCP port."));
        tools.push_back(make_tool_def(
            "close_tcp_connection",
            "Close an active IPv4 TCP connection (requires Administrator privileges).",
            std::move(props), {"local_addr", "local_port", "remote_addr", "remote_port"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("action", make_enum_prop("string", "Memory purge mode (default: purge_standby).",
            {"purge_standby", "purge_priority0_standby", "flush_modified", "empty_working_sets", "purge_all"}));
        tools.push_back(make_tool_def(
            "purge_memory",
            "Purge Windows physical memory lists (Standby List / Modified List / Working Sets, RAMMap-style) and return freed bytes.",
            std::move(props), {}, false, false));
    }

    {
        JsonValue props = JsonValue::object();
        tools.push_back(make_tool_def(
            "list_wsl_distros",
            "List installed WSL distributions, their WSL version (1 or 2), flavor, and running state.",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("distro", make_prop("string", "Optional WSL 2 distro name filter (e.g. 'Ubuntu-24.04')."));
        props.set("search", make_prop("string", "Optional filter on Linux comm, cmdline, user, or PID."));
        props.set("sort_by", make_enum_prop("string", "Sort column (default: memory).",
            {"cpu", "memory", "io", "pid", "name"}));
        props.set("limit", make_prop("integer", "Maximum processes to return (default: 50, max: 300)."));
        tools.push_back(make_tool_def(
            "list_wsl_processes",
            "Collect WSL 2 VM memory composition, CPU usage, and running Linux processes via AF_HYPERV (requires Administrator).",
            std::move(props), {}, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("pid", make_prop("integer", "Target Linux PID inside WSL 2 VM."));
        props.set("action", make_enum_prop("string", "POSIX signal action to apply.",
            {"sigterm", "sigkill", "sigstop", "sigcont"}));
        props.set("tree", make_prop("boolean", "If true, apply to entire process tree (default: false)."));
        tools.push_back(make_tool_def(
            "control_wsl_process",
            "Send SIGTERM, SIGKILL, SIGSTOP, or SIGCONT to a WSL 2 Linux process (or process tree) via AF_HYPERV.",
            std::move(props), {"pid", "action"}, false, true));
    }

    {
        JsonValue props = JsonValue::object();
        props.set("action", make_enum_prop("string", "WSL 2 VM/distro management action.",
            {"drop_caches", "terminate_distro", "shutdown_all"}));
        props.set("distro", make_prop("string", "Required when action is 'terminate_distro'."));
        tools.push_back(make_tool_def(
            "control_wsl_vm",
            "Flush WSL 2 Linux page cache (drop_caches), terminate a specific distro, or shut down all WSL instances.",
            std::move(props), {"action"}, false, true));
    }

    JsonValue res = JsonValue::object();
    res.set("tools", std::move(tools));
    return res;
}

JsonValue McpServer::handle_tools_call(const JsonValue& params) {
    const std::string name = params.get_string("name");
    JsonValue args = JsonValue::object();
    if (const auto* a = params.find("arguments"); a && a->is_object()) {
        args = *a;
    }

    if (name == "get_system_summary") return tool_get_system_summary(args);
    if (name == "list_processes") return tool_list_processes(args);
    if (name == "get_process_details") return tool_get_process_details(args);
    if (name == "get_performance") return tool_get_performance(args);
    if (name == "list_services") return tool_list_services(args);
    if (name == "list_startup_apps") return tool_list_startup_apps(args);
    if (name == "list_connections") return tool_list_connections(args);
    if (name == "find_file_locking_pids") return tool_find_file_locking_pids(args);
    if (name == "terminate_process") return tool_terminate_process(args);
    if (name == "set_process_state") return tool_set_process_state(args);
    if (name == "control_service") return tool_control_service(args);
    if (name == "create_memory_dump") return tool_create_memory_dump(args);
    if (name == "list_app_history") return tool_list_app_history(args);
    if (name == "list_users") return tool_list_users(args);
    if (name == "set_process_affinity") return tool_set_process_affinity(args);
    if (name == "run_new_task") return tool_run_new_task(args);
    if (name == "close_tcp_connection") return tool_close_tcp_connection(args);
    if (name == "purge_memory") return tool_purge_memory(args);
    if (name == "list_wsl_distros") return tool_list_wsl_distros(args);
    if (name == "list_wsl_processes") return tool_list_wsl_processes(args);
    if (name == "control_wsl_process") return tool_control_wsl_process(args);
    if (name == "control_wsl_vm") return tool_control_wsl_vm(args);

    return make_tool_text("Unknown tool: " + name, true);
}

JsonValue McpServer::tool_get_system_summary(const JsonValue& args) {
    const bool refresh = args.get_bool("refresh", false);
    auto snap = acquire_snapshot(SampleMask::Processes | SampleMask::Performance, refresh);
    if (!snap) {
        return make_tool_text("Failed to collect system snapshot.", true);
    }

    const auto& cpu = snap->performance.cpu;
    const auto& mem = snap->performance.memory;

    JsonValue cpu_obj = JsonValue::object();
    cpu_obj.set("name", cpu.name);
    cpu_obj.set("utilization_percent", cpu.total_utilization);
    cpu_obj.set("kernel_percent", cpu.kernel_utilization);
    cpu_obj.set("current_speed_ghz", cpu.current_speed_ghz);
    cpu_obj.set("physical_cores", cpu.physical_cores);
    cpu_obj.set("logical_processors", cpu.logical_processors);
    cpu_obj.set("uptime_seconds", cpu.uptime_seconds);

    JsonValue mem_obj = JsonValue::object();
    mem_obj.set("total_physical_bytes", mem.total_physical_bytes);
    mem_obj.set("in_use_bytes", mem.in_use_bytes);
    mem_obj.set("available_bytes", mem.available_bytes);
    mem_obj.set("utilization_percent", mem.utilization_percent);
    mem_obj.set("committed_bytes", mem.committed_bytes);
    mem_obj.set("commit_limit_bytes", mem.commit_limit_bytes);

    JsonValue counts = JsonValue::object();
    counts.set("processes", static_cast<uint64_t>(snap->processes.size()));
    counts.set("process_groups", static_cast<uint64_t>(snap->process_groups.size()));
    counts.set("threads", cpu.thread_count);
    counts.set("handles", cpu.handle_count);
    counts.set("disks", static_cast<uint64_t>(snap->performance.disks.size()));
    counts.set("network_adapters", static_cast<uint64_t>(snap->performance.networks.size()));
    counts.set("gpus", static_cast<uint64_t>(snap->performance.gpus.size()));

    JsonValue out = JsonValue::object();
    out.set("elevated", snap->is_elevated);
    out.set("network_etw_active", engine_.is_network_etw_active());
    out.set("cpu", std::move(cpu_obj));
    out.set("memory", std::move(mem_obj));
    out.set("counts", std::move(counts));
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_processes(const JsonValue& args) {
    auto snap = acquire_snapshot(SampleMask::Processes);
    if (!snap) {
        return make_tool_text("Failed to collect process snapshot.", true);
    }

    auto sort_col = parse_sort_column(args.get_string("sort_by", "cpu"));
    if (!sort_col) {
        return make_tool_text("Invalid 'sort_by' value.", true);
    }

    const bool descending = args.get_bool("descending", true);
    const std::string search = args.get_string("search");
    const bool include_windows = args.get_bool("include_windows", false);
    int64_t limit = args.get_int("limit", 30);
    if (limit <= 0) limit = 30;
    if (limit > 200) limit = 200;

    auto list = SnapshotQuery::query_processes(*snap, *sort_col, {search, descending});
    JsonValue items = JsonValue::array();
    for (const auto* p : list) {
        if (items.arr_val.size() >= static_cast<std::size_t>(limit)) break;
        items.push_back(process_summary_to_json(*p, include_windows));
    }

    JsonValue out = JsonValue::object();
    out.set("total_matched", static_cast<uint64_t>(list.size()));
    out.set("returned", static_cast<uint64_t>(items.arr_val.size()));
    out.set("processes", std::move(items));
    return make_tool_json(out);
}

JsonValue McpServer::tool_get_process_details(const JsonValue& args) {
    uint32_t pid = 0;
    if (!args.try_get_u32("pid", pid)) {
        return make_tool_text("Missing or invalid unsigned integer parameter 'pid'.", true);
    }
    const bool include_wct = args.get_bool("include_wait_chain", false);

    auto snap = acquire_snapshot(SampleMask::Processes);
    if (!snap) {
        return make_tool_text("Failed to collect process snapshot.", true);
    }

    const ProcessInfo* p = SnapshotQuery::find_process_by_pid(*snap, pid);
    if (!p) {
        return make_tool_text("Process not found for PID " + std::to_string(pid), true);
    }

    JsonValue out = process_summary_to_json(*p, true);
    out.set("session_id", p->session_id);
    out.set("publisher", p->publisher);
    out.set("image_path", p->image_path);
    out.set("command_line", p->command_line);
    out.set("priority", process_priority_str(p->priority));
    out.set("arch", process_arch_str(p->arch));
    out.set("integrity", integrity_str(p->integrity));
    out.set("cpu_time_100ns", p->cpu_time_100ns);
    out.set("commit_bytes", p->commit_bytes);
    out.set("peak_working_set_bytes", p->peak_working_set_bytes);
    out.set("virtual_size_bytes", p->virtual_size_bytes);
    out.set("paged_pool_bytes", p->paged_pool_bytes);
    out.set("non_paged_pool_bytes", p->non_paged_pool_bytes);
    out.set("io_read_bytes", p->io_read_bytes);
    out.set("io_write_bytes", p->io_write_bytes);
    out.set("gpu_dedicated_bytes", p->gpu_dedicated_bytes);
    out.set("gpu_shared_bytes", p->gpu_shared_bytes);
    out.set("gpu_engine", p->gpu_engine);
    out.set("is_critical_system", p->is_critical_system);

    if (include_wct) {
        auto wct = ProcessController::analyze_wait_chain(pid);
        if (wct.ok()) {
            JsonValue chains = JsonValue::array();
            for (const auto& c : wct.value) {
                JsonValue cobj = JsonValue::object();
                cobj.set("root_thread_id", c.root_thread_id);
                cobj.set("is_deadlock", c.is_deadlock);
                JsonValue nodes = JsonValue::array();
                for (const auto& n : c.nodes) {
                    JsonValue nobj = JsonValue::object();
                    nobj.set("thread_id", n.thread_id);
                    nobj.set("process_id", n.process_id);
                    nobj.set("object_type", n.object_type);
                    nobj.set("object_name", n.object_name);
                    nobj.set("status", n.status);
                    nodes.push_back(std::move(nobj));
                }
                cobj.set("nodes", std::move(nodes));
                chains.push_back(std::move(cobj));
            }
            out.set("wait_chains", std::move(chains));
        } else {
            out.set("wait_chain_error", wct.status.message.empty() ? error_code_str(wct.status.code) : wct.status.message);
        }
    }

    return make_tool_json(out);
}

JsonValue McpServer::tool_get_performance(const JsonValue& args) {
    const bool refresh = args.get_bool("refresh", false);
    auto snap = acquire_snapshot(SampleMask::Performance, refresh);
    if (!snap) {
        return make_tool_text("Failed to collect performance snapshot.", true);
    }

    const auto& perf = snap->performance;

    JsonValue cpu = JsonValue::object();
    cpu.set("name", perf.cpu.name);
    cpu.set("sockets", perf.cpu.sockets);
    cpu.set("physical_cores", perf.cpu.physical_cores);
    cpu.set("logical_processors", perf.cpu.logical_processors);
    cpu.set("base_speed_ghz", perf.cpu.base_speed_ghz);
    cpu.set("current_speed_ghz", perf.cpu.current_speed_ghz);
    cpu.set("total_utilization", perf.cpu.total_utilization);
    cpu.set("kernel_utilization", perf.cpu.kernel_utilization);
    cpu.set("l1_cache_bytes", perf.cpu.l1_cache_bytes);
    cpu.set("l2_cache_bytes", perf.cpu.l2_cache_bytes);
    cpu.set("l3_cache_bytes", perf.cpu.l3_cache_bytes);
    if (perf.cpu.power_watts >= 0.0) cpu.set("power_watts", perf.cpu.power_watts);
    JsonValue per_core = JsonValue::array();
    for (double u : perf.cpu.per_core_utilization) {
        per_core.push_back(u);
    }
    cpu.set("per_core_utilization", std::move(per_core));

    JsonValue mem = JsonValue::object();
    mem.set("total_physical_bytes", perf.memory.total_physical_bytes);
    mem.set("in_use_bytes", perf.memory.in_use_bytes);
    mem.set("available_bytes", perf.memory.available_bytes);
    mem.set("standby_bytes", perf.memory.standby_bytes);
    mem.set("modified_bytes", perf.memory.modified_bytes);
    mem.set("free_bytes", perf.memory.free_bytes);
    mem.set("committed_bytes", perf.memory.committed_bytes);
    mem.set("commit_limit_bytes", perf.memory.commit_limit_bytes);
    mem.set("cached_bytes", perf.memory.cached_bytes);
    mem.set("paged_pool_bytes", perf.memory.paged_pool_bytes);
    mem.set("non_paged_pool_bytes", perf.memory.non_paged_pool_bytes);
    mem.set("speed_mts", perf.memory.speed_mts);
    mem.set("slots_used", perf.memory.slots_used);
    mem.set("slots_total", perf.memory.slots_total);
    mem.set("form_factor", perf.memory.form_factor);
    mem.set("utilization_percent", perf.memory.utilization_percent);

    JsonValue disks = JsonValue::array();
    for (const auto& d : perf.disks) {
        JsonValue dobj = JsonValue::object();
        dobj.set("index", d.index);
        dobj.set("name", d.name);
        dobj.set("model", d.model);
        dobj.set("drive_letters", d.drive_letters);
        dobj.set("media_type", media_type_str(d.media_type));
        dobj.set("capacity_bytes", d.capacity_bytes);
        dobj.set("active_time_percent", d.active_time_percent);
        dobj.set("avg_response_time_ms", d.avg_response_time_ms);
        dobj.set("read_bytes_per_sec", d.read_bytes_per_sec);
        dobj.set("write_bytes_per_sec", d.write_bytes_per_sec);
        if (d.temperature_c >= 0.0) dobj.set("temperature_c", d.temperature_c);
        disks.push_back(std::move(dobj));
    }

    JsonValue nets = JsonValue::array();
    for (const auto& n : perf.networks) {
        JsonValue nobj = JsonValue::object();
        nobj.set("name", n.name);
        nobj.set("description", n.description);
        nobj.set("connection_type", n.connection_type);
        nobj.set("ipv4_address", n.ipv4_address);
        nobj.set("ipv6_address", n.ipv6_address);
        nobj.set("connected", n.connected);
        nobj.set("link_speed_bps", n.link_speed_bps);
        nobj.set("send_bps", n.send_bps);
        nobj.set("recv_bps", n.recv_bps);
        if (!n.ssid.empty()) {
            nobj.set("ssid", n.ssid);
            nobj.set("signal_strength", n.signal_strength);
        }
        nets.push_back(std::move(nobj));
    }

    JsonValue gpus = JsonValue::array();
    for (const auto& g : perf.gpus) {
        JsonValue gobj = JsonValue::object();
        gobj.set("index", g.index);
        gobj.set("name", g.name);
        gobj.set("driver_version", g.driver_version);
        gobj.set("overall_utilization", g.overall_utilization);
        gobj.set("dedicated_used_bytes", g.dedicated_used_bytes);
        gobj.set("dedicated_total_bytes", g.dedicated_total_bytes);
        gobj.set("shared_used_bytes", g.shared_used_bytes);
        gobj.set("shared_total_bytes", g.shared_total_bytes);
        if (g.temperature_c >= 0.0) gobj.set("temperature_c", g.temperature_c);
        if (g.power_watts >= 0.0) gobj.set("power_watts", g.power_watts);
        gpus.push_back(std::move(gobj));
    }

    JsonValue out = JsonValue::object();
    out.set("cpu", std::move(cpu));
    out.set("memory", std::move(mem));
    out.set("disks", std::move(disks));
    out.set("networks", std::move(nets));
    out.set("gpus", std::move(gpus));
    if (perf.battery.present) {
        JsonValue bat = JsonValue::object();
        bat.set("ac_online", perf.battery.ac_online);
        bat.set("is_charging", perf.battery.is_charging);
        bat.set("charge_percent", perf.battery.charge_percent);
        bat.set("power_watts", perf.battery.power_watts);
        bat.set("health_percent", perf.battery.health_percent);
        out.set("battery", std::move(bat));
    }
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_services(const JsonValue& args) {
    auto snap = acquire_snapshot(SampleMask::Services, true);
    if (!snap) {
        return make_tool_text("Failed to collect services snapshot.", true);
    }

    const std::string search = args.get_string("search");
    const std::string state_filter = to_lower_ascii(args.get_string("state", "all"));
    int64_t limit = args.get_int("limit", 50);
    if (limit <= 0) limit = 50;
    if (limit > 300) limit = 300;

    auto list = SnapshotQuery::query_services(*snap, ServiceSortColumn::Name, {search, false});
    JsonValue items = JsonValue::array();
    std::size_t matched = 0;
    for (const auto* s : list) {
        const char* st_str = service_state_str(s->state);
        if (state_filter != "all" && state_filter != st_str) {
            continue;
        }
        ++matched;
        if (items.arr_val.size() < static_cast<std::size_t>(limit)) {
            JsonValue obj = JsonValue::object();
            obj.set("name", s->name);
            obj.set("display_name", s->display_name);
            obj.set("pid", s->pid);
            obj.set("state", st_str);
            if (!s->group.empty()) obj.set("group", s->group);
            if (!s->description.empty()) obj.set("description", s->description);
            items.push_back(std::move(obj));
        }
    }

    JsonValue out = JsonValue::object();
    out.set("total_matched", static_cast<uint64_t>(matched));
    out.set("returned", static_cast<uint64_t>(items.arr_val.size()));
    out.set("services", std::move(items));
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_startup_apps(const JsonValue& args) {
    auto snap = acquire_snapshot(SampleMask::Startup, true);
    if (!snap) {
        return make_tool_text("Failed to collect startup apps snapshot.", true);
    }

    const std::string search = args.get_string("search");
    auto list = SnapshotQuery::query_startup_apps(*snap, search);
    JsonValue items = JsonValue::array();
    for (const auto* s : list) {
        JsonValue obj = JsonValue::object();
        obj.set("id", s->id);
        obj.set("name", s->name);
        obj.set("enabled", s->enabled);
        if (!s->publisher.empty()) obj.set("publisher", s->publisher);
        if (!s->command.empty()) obj.set("command", s->command);
        if (!s->target_path.empty()) obj.set("target_path", s->target_path);
        if (!s->location.empty()) obj.set("location", s->location);
        items.push_back(std::move(obj));
    }

    JsonValue out = JsonValue::object();
    out.set("count", static_cast<uint64_t>(items.arr_val.size()));
    out.set("startup_apps", std::move(items));
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_connections(const JsonValue& args) {
    auto snap = acquire_snapshot(SampleMask::Processes | SampleMask::Connections, true);
    if (!snap) {
        return make_tool_text("Failed to collect network connections.", true);
    }

    const bool has_pid = (args.find("pid") != nullptr && args.find("pid")->is_number());
    const uint32_t pid_filter = args.get_u32("pid");
    const std::string proto_filter = to_lower_ascii(args.get_string("protocol", "all"));
    int64_t limit = args.get_int("limit", 100);
    if (limit <= 0) limit = 100;
    if (limit > 500) limit = 500;

    JsonValue items = JsonValue::array();
    std::size_t matched = 0;
    for (const auto& c : snap->connections) {
        if (has_pid && c.pid != pid_filter) continue;
        if (proto_filter != "all" && to_lower_ascii(c.protocol) != proto_filter) continue;
        ++matched;
        if (items.arr_val.size() < static_cast<std::size_t>(limit)) {
            JsonValue obj = JsonValue::object();
            obj.set("protocol", c.protocol);
            obj.set("local_addr", c.local_addr);
            obj.set("local_port", static_cast<uint32_t>(c.local_port));
            obj.set("remote_addr", c.remote_addr);
            obj.set("remote_port", static_cast<uint32_t>(c.remote_port));
            obj.set("state", c.state);
            obj.set("pid", c.pid);
            obj.set("process_name", c.process_name);
            items.push_back(std::move(obj));
        }
    }

    JsonValue out = JsonValue::object();
    out.set("total_matched", static_cast<uint64_t>(matched));
    out.set("returned", static_cast<uint64_t>(items.arr_val.size()));
    out.set("connections", std::move(items));
    return make_tool_json(out);
}

JsonValue McpServer::tool_find_file_locking_pids(const JsonValue& args) {
    const std::string file_path = args.get_string("file_path");
    if (file_path.empty()) {
        return make_tool_text("Missing required string parameter 'file_path'.", true);
    }

    auto res = SystemController::find_file_locking_pids(file_path);
    if (!res.ok()) {
        return make_status_tool_result(res.status, "find_file_locking_pids");
    }

    JsonValue pids = JsonValue::array();
    for (uint32_t pid : res.value) {
        pids.push_back(pid);
    }
    JsonValue out = JsonValue::object();
    out.set("ok", true);
    out.set("file_path", file_path);
    out.set("locking_pids", std::move(pids));
    return make_tool_json(out);
}

JsonValue McpServer::tool_terminate_process(const JsonValue& args) {
    uint32_t pid = 0;
    if (!args.try_get_u32("pid", pid)) {
        return make_tool_text("Missing or invalid unsigned integer parameter 'pid'.", true);
    }
    const bool tree = args.get_bool("tree", false);

    Status st = tree ? ProcessController::terminate_process_tree(pid)
                     : ProcessController::terminate_process(pid);
    JsonValue extra = JsonValue::object();
    extra.set("pid", pid);
    extra.set("tree", tree);
    return make_status_tool_result(st, "terminate_process", std::move(extra));
}

JsonValue McpServer::tool_set_process_state(const JsonValue& args) {
    uint32_t pid = 0;
    if (!args.try_get_u32("pid", pid)) {
        return make_tool_text("Missing or invalid unsigned integer parameter 'pid'.", true);
    }
    const std::string action = to_lower_ascii(args.get_string("action"));

    JsonValue extra = JsonValue::object();
    extra.set("pid", pid);

    if (action == "suspend") {
        return make_status_tool_result(ProcessController::suspend_process(pid), action, std::move(extra));
    }
    if (action == "resume") {
        return make_status_tool_result(ProcessController::resume_process(pid), action, std::move(extra));
    }
    if (action == "restart") {
        auto r = ProcessController::restart_process(pid);
        if (r.ok()) extra.set("new_pid", r.value);
        return make_status_tool_result(r.status, action, std::move(extra));
    }
    if (action == "set_priority") {
        auto prio = parse_priority(args.get_string("priority"));
        if (!prio) {
            return make_tool_text("Invalid or missing 'priority' for action 'set_priority'.", true);
        }
        return make_status_tool_result(ProcessController::set_priority(pid, *prio), action, std::move(extra));
    }
    if (action == "set_efficiency_mode") {
        const auto* en = args.find("enable");
        if (!en || !en->is_bool()) {
            return make_tool_text("Missing boolean 'enable' for action 'set_efficiency_mode'.", true);
        }
        extra.set("enable", en->bool_val);
        return make_status_tool_result(ProcessController::set_efficiency_mode(pid, en->bool_val), action, std::move(extra));
    }

    return make_tool_text("Invalid 'action': " + action, true);
}

JsonValue McpServer::tool_control_service(const JsonValue& args) {
    const std::string service_name = args.get_string("service_name");
    const std::string action = to_lower_ascii(args.get_string("action"));
    if (service_name.empty()) {
        return make_tool_text("Missing required parameter 'service_name'.", true);
    }

    JsonValue extra = JsonValue::object();
    extra.set("service_name", service_name);

    if (action == "start") {
        return make_status_tool_result(ServiceController::start_service(service_name), action, std::move(extra));
    }
    if (action == "stop") {
        return make_status_tool_result(ServiceController::stop_service(service_name), action, std::move(extra));
    }
    if (action == "restart") {
        return make_status_tool_result(ServiceController::restart_service(service_name), action, std::move(extra));
    }
    return make_tool_text("Invalid 'action': " + action, true);
}

JsonValue McpServer::tool_create_memory_dump(const JsonValue& args) {
    uint32_t pid = 0;
    if (!args.try_get_u32("pid", pid)) {
        return make_tool_text("Missing or invalid unsigned integer parameter 'pid'.", true);
    }
    const std::string output_path = args.get_string("output_path");
    if (output_path.empty()) {
        return make_tool_text("Missing required string parameter 'output_path'.", true);
    }
    const bool full_memory = args.get_bool("full_memory", false);

    JsonValue extra = JsonValue::object();
    extra.set("pid", pid);
    extra.set("output_path", output_path);
    extra.set("full_memory", full_memory);
    return make_status_tool_result(
        ProcessController::create_memory_dump(pid, output_path, full_memory),
        "create_memory_dump",
        std::move(extra));
}

JsonValue McpServer::tool_list_app_history(const JsonValue& args) {
    const std::string search = to_lower_ascii(args.get_string("search"));
    const int64_t limit = std::clamp<int64_t>(args.get_int("limit", 50), 1, 300);

    auto snap = acquire_snapshot(SampleMask::AppHistory, false);
    if (!snap) return make_tool_text("Failed to collect App History snapshot.", true);

    JsonValue arr = JsonValue::array();
    int64_t count = 0;
    for (const auto& e : snap->app_history) {
        if (!search.empty() &&
            to_lower_ascii(e.app_name).find(search) == std::string::npos &&
            to_lower_ascii(e.package_family_name).find(search) == std::string::npos) {
            continue;
        }
        JsonValue item = JsonValue::object();
        item.set("app_name", e.app_name);
        item.set("package_family_name", e.package_family_name);
        item.set("publisher", e.publisher);
        item.set("cpu_time_ms", e.cpu_time_ms);
        item.set("network_bytes", e.network_bytes);
        item.set("is_packaged", e.is_packaged);
        arr.push_back(std::move(item));
        if (++count >= limit) break;
    }

    JsonValue out = JsonValue::object();
    out.set("srum_loaded", snap->srum_loaded);
    out.set("srum_status", snap->srum_status);
    out.set("total_count", static_cast<uint64_t>(snap->app_history.size()));
    out.set("items", std::move(arr));
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_users(const JsonValue&) {
    auto snap = acquire_snapshot(SampleMask::Users, false);
    if (!snap) return make_tool_text("Failed to collect Users snapshot.", true);

    JsonValue arr = JsonValue::array();
    for (const auto& u : snap->users) {
        JsonValue item = JsonValue::object();
        item.set("session_id", u.session_id);
        item.set("user_name", u.user_name);
        item.set("domain", u.domain);
        item.set("session_name", u.session_name);
        const char* st_str = (u.state == UserSessionState::Active) ? "Active"
                             : ((u.state == UserSessionState::Disconnected) ? "Disconnected" : "Unknown");
        item.set("state", st_str);
        item.set("process_count", static_cast<uint64_t>(u.process_pids.size()));
        item.set("cpu_percent", u.cpu_percent);
        item.set("memory_bytes", u.memory_bytes);
        item.set("disk_bytes_per_sec", u.disk_bytes_per_sec);
        item.set("network_bytes_per_sec", u.network_bytes_per_sec);
        arr.push_back(std::move(item));
    }
    JsonValue out = JsonValue::object();
    out.set("users", std::move(arr));
    return make_tool_json(out);
}

JsonValue McpServer::tool_set_process_affinity(const JsonValue& args) {
    uint32_t pid = 0;
    uint64_t mask = 0;
    if (!args.try_get_u32("pid", pid) || !args.try_get_u64("affinity_mask", mask)) {
        return make_tool_text("Missing or invalid unsigned integer parameters 'pid' and 'affinity_mask'.", true);
    }
    JsonValue extra = JsonValue::object();
    extra.set("pid", pid);
    extra.set("affinity_mask", mask);
    return make_status_tool_result(ProcessController::set_affinity(pid, mask), "set_process_affinity", std::move(extra));
}

JsonValue McpServer::tool_run_new_task(const JsonValue& args) {
    const std::string file = args.get_string("file");
    if (file.empty()) {
        return make_tool_text("Missing required parameter 'file'.", true);
    }
    const std::string cmd_args = args.get_string("args");
    const bool as_admin = args.get_bool("run_as_admin", false);
    JsonValue extra = JsonValue::object();
    extra.set("file", file);
    extra.set("args", cmd_args);
    extra.set("run_as_admin", as_admin);
    return make_status_tool_result(
        SystemController::run_new_task(file, cmd_args, as_admin),
        "run_new_task",
        std::move(extra));
}

JsonValue McpServer::tool_close_tcp_connection(const JsonValue& args) {
    const std::string laddr = args.get_string("local_addr");
    const std::string raddr = args.get_string("remote_addr");
    uint32_t lport_u32 = 0, rport_u32 = 0;
    if (laddr.empty() || raddr.empty() ||
        !args.try_get_u32("local_port", lport_u32) || !args.try_get_u32("remote_port", rport_u32) ||
        lport_u32 == 0 || lport_u32 > 65535 || rport_u32 == 0 || rport_u32 > 65535) {
        return make_tool_text("Missing or invalid local_addr/local_port/remote_addr/remote_port (ports must be 1..65535).", true);
    }
    const uint16_t lport = static_cast<uint16_t>(lport_u32);
    const uint16_t rport = static_cast<uint16_t>(rport_u32);

    auto parse_ipv4_nl = [](const std::string& s, uint32_t& out) -> bool {
        unsigned int a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(s.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
        if (a > 255 || b > 255 || c > 255 || d > 255) return false;
        out = (a) | (b << 8) | (c << 16) | (d << 24);
        return true;
    };

    uint32_t lv4 = 0, rv4 = 0;
    if (!parse_ipv4_nl(laddr, lv4) || !parse_ipv4_nl(raddr, rv4)) {
        return make_tool_text("Invalid IPv4 address format.", true);
    }

    JsonValue extra = JsonValue::object();
    extra.set("local_addr", laddr);
    extra.set("local_port", static_cast<uint64_t>(lport));
    extra.set("remote_addr", raddr);
    extra.set("remote_port", static_cast<uint64_t>(rport));
    return make_status_tool_result(
        ConnectionCollector::close_tcp_connection(lv4, lport, rv4, rport),
        "close_tcp_connection",
        std::move(extra));
}

JsonValue McpServer::tool_purge_memory(const JsonValue& args) {
    const std::string act_s = to_lower_ascii(args.get_string("action", "purge_standby"));
    SystemController::MemoryPurgeAction act = SystemController::MemoryPurgeAction::PurgeStandbyList;
    if (act_s == "purge_standby") act = SystemController::MemoryPurgeAction::PurgeStandbyList;
    else if (act_s == "purge_priority0_standby") act = SystemController::MemoryPurgeAction::PurgePriority0Standby;
    else if (act_s == "flush_modified") act = SystemController::MemoryPurgeAction::FlushModifiedList;
    else if (act_s == "empty_working_sets") act = SystemController::MemoryPurgeAction::EmptyWorkingSets;
    else if (act_s == "purge_all") act = SystemController::MemoryPurgeAction::PurgeAll;
    else return make_tool_text("Invalid 'action': " + act_s, true);

    auto res = SystemController::purge_system_memory(act);
    JsonValue out = JsonValue::object();
    out.set("action", act_s);
    out.set("ok", res.status.ok());
    out.set("before_available_bytes", res.before_available_bytes);
    out.set("after_available_bytes", res.after_available_bytes);
    out.set("freed_bytes", res.freed_bytes);
    if (!res.status.ok()) {
        out.set("error", res.status.message.empty() ? error_code_str(res.status.code) : res.status.message);
    }
    return make_tool_json(out, !res.status.ok());
}

JsonValue McpServer::tool_list_wsl_distros(const JsonValue&) {
    auto probe = WslManager::probe_wsl2_status(false);
    JsonValue arr = JsonValue::array();
    for (const auto& d : probe.distros) {
        JsonValue item = JsonValue::object();
        item.set("name", d.name);
        item.set("version", static_cast<int64_t>(d.version));
        item.set("flavor", d.flavor);
        item.set("is_running", d.is_running);
        item.set("is_default", d.is_default);
        arr.push_back(std::move(item));
    }
    JsonValue out = JsonValue::object();
    out.set("has_wsl2_installed", probe.has_wsl2_installed);
    out.set("wsl2_running", probe.wsl2_running);
    out.set("distros", std::move(arr));
    return make_tool_json(out);
}

JsonValue McpServer::tool_list_wsl_processes(const JsonValue& args) {
    const std::string distro_filter = args.get_string("distro");
    const std::string search = to_lower_ascii(args.get_string("search"));
    const std::string sort_by = to_lower_ascii(args.get_string("sort_by", "memory"));
    const int64_t limit = std::clamp<int64_t>(args.get_int("limit", 50), 1, 300);

    auto probe = WslManager::probe_wsl2_status(false);
    auto snap_win = acquire_snapshot(SampleMask::Processes, false);
    uint64_t vmmem_ws = 0;
    if (snap_win) {
        for (const auto& p : snap_win->processes) {
            std::string ln = to_lower_ascii(p.name);
            if (ln == "vmmem" || ln == "vmmem.exe" || ln == "vmmemwsl" || ln == "vmmemwsl.exe") {
                vmmem_ws += p.working_set_bytes;
            }
        }
    }

    auto ws = wsl_manager_.collect_snapshot(vmmem_ws, probe.distros);
    if (!ws.hvsocket_connected) {
        JsonValue out = JsonValue::object();
        out.set("wsl2_running", probe.wsl2_running);
        out.set("hvsocket_connected", false);
        out.set("requires_elevation", ws.requires_elevation);
        out.set("error", ws.error_message);
        return make_tool_json(out, true);
    }

    std::vector<const WslProcessInfo*> list;
    for (const auto& p : ws.processes) {
        if (!distro_filter.empty() && p.distro != distro_filter) continue;
        if (!search.empty() &&
            to_lower_ascii(p.comm).find(search) == std::string::npos &&
            to_lower_ascii(p.cmdline).find(search) == std::string::npos &&
            to_lower_ascii(p.username).find(search) == std::string::npos &&
            std::to_string(p.pid).find(search) == std::string::npos) {
            continue;
        }
        list.push_back(&p);
    }

    std::stable_sort(list.begin(), list.end(), [&](const WslProcessInfo* a, const WslProcessInfo* b) {
        if (sort_by == "cpu") return a->cpu_percent > b->cpu_percent;
        if (sort_by == "io") return (a->io_read_bps + a->io_write_bps) > (b->io_read_bps + b->io_write_bps);
        if (sort_by == "pid") return a->pid < b->pid;
        if (sort_by == "name") return a->comm < b->comm;
        return a->rss_bytes > b->rss_bytes;
    });

    JsonValue arr = JsonValue::array();
    int64_t count = 0;
    for (const auto* p : list) {
        JsonValue item = JsonValue::object();
        item.set("pid", p->pid);
        item.set("ppid", p->ppid);
        item.set("distro", p->distro);
        item.set("comm", p->comm);
        item.set("username", p->username);
        item.set("threads", p->threads);
        item.set("cpu_percent", p->cpu_percent);
        item.set("rss_bytes", p->rss_bytes);
        item.set("io_read_bps", p->io_read_bps);
        item.set("io_write_bps", p->io_write_bps);
        item.set("state", std::string(1, p->state));
        item.set("cmdline", p->cmdline);
        arr.push_back(std::move(item));
        if (++count >= limit) break;
    }

    JsonValue out = JsonValue::object();
    out.set("hvsocket_connected", true);
    out.set("cpu_percent", ws.cpu_percent);
    out.set("ncpu", ws.ncpu);
    out.set("mem_total_bytes", ws.mem_total_bytes);
    out.set("mem_used_bytes", ws.mem_used_bytes);
    out.set("mem_cache_bytes", ws.mem_cache_bytes);
    out.set("vmmem_working_set_bytes", ws.vmmem_working_set_bytes);
    out.set("total_matched", static_cast<uint64_t>(list.size()));
    out.set("processes", std::move(arr));
    return make_tool_json(out);
}

JsonValue McpServer::tool_control_wsl_process(const JsonValue& args) {
    uint32_t pid = 0;
    if (!args.try_get_u32("pid", pid)) {
        return make_tool_text("Missing or invalid unsigned integer parameter 'pid'.", true);
    }
    const std::string action = to_lower_ascii(args.get_string("action"));
    const bool tree = args.get_bool("tree", false);

    int sig = 15;
    if (action == "sigterm") sig = 15;
    else if (action == "sigkill") sig = 9;
    else if (action == "sigstop") sig = 19;
    else if (action == "sigcont") sig = 18;
    else return make_tool_text("Invalid 'action': " + action, true);

    JsonValue extra = JsonValue::object();
    extra.set("pid", pid);
    extra.set("tree", tree);
    return make_status_tool_result(wsl_manager_.send_signal(pid, sig, tree), action, std::move(extra));
}

JsonValue McpServer::tool_control_wsl_vm(const JsonValue& args) {
    const std::string action = to_lower_ascii(args.get_string("action"));
    const std::string distro = args.get_string("distro");
    JsonValue extra = JsonValue::object();
    if (!distro.empty()) extra.set("distro", distro);

    if (action == "drop_caches") {
        return make_status_tool_result(wsl_manager_.drop_caches(), action, std::move(extra));
    }
    if (action == "terminate_distro") {
        if (distro.empty()) return make_tool_text("Missing required parameter 'distro'.", true);
        return make_status_tool_result(WslManager::terminate_distro(distro), action, std::move(extra));
    }
    if (action == "shutdown_all") {
        auto st = WslManager::shutdown_all();
        wsl_manager_.disconnect();
        return make_status_tool_result(st, action, std::move(extra));
    }
    return make_tool_text("Invalid 'action': " + action, true);
}

} // namespace ktm::mcp
