#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "win32_tray.hpp"
#include "ktm/platform_hooks.hpp"
#include "ktm/win_utils.hpp"

#if defined(_WIN32)
#include <Windows.h>
#endif
#if defined(_WIN32)
#include <dwmapi.h>
#endif

#include <algorithm>
#include <cstdio>
#include <thread>
#include <unordered_map>

namespace ktm::ui {

namespace {

enum class ProcColId : uint8_t {
    Name = 0,
    Pid,
    Type,
    Status,
    Publisher,
    ImageName,
    CommandLine,
    Cpu,
    Memory,
    Disk,
    Network,
    Gpu,
    GpuEngine,
    PowerUsage
};

struct ProcColMeta {
    ProcColId id;
    const char* title;
    float width;
    bool numeric;
    bool has_summary;
    bool default_on;
};

constexpr ProcColMeta kProcCols[] = {
    {ProcColId::Name,        "Name",         250.0f, false, false, true},
    {ProcColId::Pid,         "PID",           74.0f, true,  false, false},
    {ProcColId::Type,        "Type",          92.0f, false, false, false},
    {ProcColId::Status,      "Status",          52.0f, false, false, true},
    {ProcColId::Publisher,   "Publisher",       156.0f, false, false, false},
    {ProcColId::ImageName,   "Process name",     146.0f, false, false, false},
    {ProcColId::CommandLine, "Command line",       240.0f, false, false, false},
    {ProcColId::Cpu,         "CPU",           84.0f, true,  true,  true},
    {ProcColId::Memory,      "Memory",         100.0f, true,  true,  true},
    {ProcColId::Disk,        "Disk",          94.0f, true,  true,  true},
    {ProcColId::Network,     "Network",          94.0f, true,  true,  true},
    {ProcColId::Gpu,         "GPU",           80.0f, true,  true,  true},
    {ProcColId::GpuEngine,   "GPU engine",   152.0f, false, false, true},
    {ProcColId::PowerUsage,  "Power usage", 118.0f, false, false, true},
};

constexpr size_t kProcColCount = sizeof(kProcCols) / sizeof(kProcCols[0]);

inline std::string lower_copy(const std::string& s) { return ktm::win::to_lower_ascii(s); }

const char* category_label(ktm::ProcessCategory cat) noexcept {
    switch (cat) {
        case ktm::ProcessCategory::App:        return KTMT("Apps");
        case ktm::ProcessCategory::Background: return KTMT("Background processes");
        case ktm::ProcessCategory::Windows:    return KTMT("Windows processes");
        default:                               return "-";
    }
}

void ensure_proc_cols_init(UiAppState& state) {
    if (state.proc_visible_cols.size() != kProcColCount) {
        state.proc_visible_cols.resize(kProcColCount);
        for (size_t i = 0; i < kProcColCount; ++i) {
            state.proc_visible_cols[i] = kProcCols[i].default_on;
        }
    }
    state.proc_visible_cols[0] = true; // Name always visible
    if (state.proc_col_widths.size() != kProcColCount) {
        state.proc_col_widths.resize(kProcColCount);
        for (size_t i = 0; i < kProcColCount; ++i) {
            state.proc_col_widths[i] = kProcCols[i].width;
        }
    }
}

std::vector<size_t> active_proc_col_indices(const UiAppState& state) {
    std::vector<size_t> out;
    out.push_back(0);
    for (size_t i = 1; i < kProcColCount && i < state.proc_visible_cols.size(); ++i) {
        if (state.proc_visible_cols[i]) out.push_back(i);
    }
    return out;
}

bool is_windows_system_path(const std::string& image_path) {
    if (image_path.empty()) return false;
    std::string p = lower_copy(image_path);
    for (char& c : p) {
        if (c == '/') c = '\\';
    }
    static const std::string kWinDir = []() {
#if defined(_WIN32)
        wchar_t buf[MAX_PATH]{};
        UINT n = ::GetWindowsDirectoryW(buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::string s = lower_copy(ktm::win::wide_to_utf8(std::wstring(buf, n)));
            for (char& c : s) if (c == '/') c = '\\';
            if (!s.empty() && s.back() != '\\') s.push_back('\\');
            return s;
        }
#endif
        return std::string("c:\\windows\\");
    }();
    if (p.rfind(kWinDir, 0) == 0) return true;
    if (p.find("\\windows defender\\") != std::string::npos ||
        p.find("\\windows defender advanced threat protection\\") != std::string::npos ||
        p.find("\\windows security\\") != std::string::npos ||
        p.find("\\windows nt\\") != std::string::npos ||
        p.find("\\windowsapps\\microsoft.") != std::string::npos ||
        p.find("\\windowsapps\\microsoftwindows.") != std::string::npos ||
        p.find("\\windowsapps\\windows.") != std::string::npos) {
        return true;
    }
    return false;
}

bool is_windows_system_process(const ktm::ProcessInfo& p) {
    if (p.pid <= 4 || p.pid == 0xFFFFFFFEu) return true;
    if (p.category == ktm::ProcessCategory::Windows ||
        p.is_critical_system ||
        p.is_windows_os_binary) {
        return true;
    }
    if (is_windows_system_path(p.image_path)) return true;
    if (!p.package_full_name.empty()) {
        std::string pkg = lower_copy(p.package_full_name);
        if (pkg.rfind("microsoft.", 0) == 0 ||
            pkg.rfind("microsoftwindows.", 0) == 0 ||
            pkg.rfind("windows.", 0) == 0) {
            return true;
        }
    }
    if (p.image_path.empty()) {
        std::string usr = lower_copy(p.user_name);
        if (usr == "system" || usr == "local service" || usr == "network service" ||
            usr.find("\\system") != std::string::npos) {
            return true;
        }
        std::string nm = lower_copy(p.name);
        if (nm == "registry" || nm == "memory compression" || nm == "secure system" ||
            nm == "system" || nm == "system idle process" || nm == "vmmem" ||
            nm == "vmmemwsl" || nm == "system interrupts") {
            return true;
        }
    }
    return false;
}

std::vector<ktui::DataGridColumn> build_proc_grid_columns(const UiAppState& state) {
    std::vector<ktui::DataGridColumn> cols;
    const auto active = active_proc_col_indices(state);
    cols.reserve(active.size());
    for (size_t idx : active) {
        const auto& m = kProcCols[idx];
        float w = (idx < state.proc_col_widths.size() && state.proc_col_widths[idx] >= 36.0f)
                      ? state.proc_col_widths[idx]
                      : m.width;
        ktui::DataGridColumn c(KTMT(m.title));
        c.width(w).sortable(true).numeric(m.numeric);
        if (m.has_summary) {
            c.summary("0%");
        }
        cols.push_back(std::move(c));
    }
    return cols;
}

ktm::ProcessSortColumn map_proc_col_id(ProcColId cid) noexcept {
    switch (cid) {
        case ProcColId::Name:        return ktm::ProcessSortColumn::Name;
        case ProcColId::Pid:         return ktm::ProcessSortColumn::Pid;
        case ProcColId::Status:      return ktm::ProcessSortColumn::Status;
        case ProcColId::Cpu:         return ktm::ProcessSortColumn::Cpu;
        case ProcColId::Memory:      return ktm::ProcessSortColumn::Memory;
        case ProcColId::Disk:        return ktm::ProcessSortColumn::Disk;
        case ProcColId::Network:     return ktm::ProcessSortColumn::Network;
        case ProcColId::Gpu:         return ktm::ProcessSortColumn::Gpu;
        default:                     return ktm::ProcessSortColumn::Name;
    }
}

bool needs_custom_group_sort(ProcColId cid) noexcept {
    return cid == ProcColId::Type || cid == ProcColId::Publisher ||
           cid == ProcColId::ImageName || cid == ProcColId::CommandLine ||
           cid == ProcColId::GpuEngine || cid == ProcColId::PowerUsage;
}

int cmp_power_trend(ktm::PowerUsageLevel la, ktm::PowerUsageTrend ta,
                    ktm::PowerUsageLevel lb, ktm::PowerUsageTrend tb) noexcept {
    if (la != lb) return (la < lb) ? -1 : 1;
    auto rank = [](ktm::PowerUsageTrend t) noexcept {
        return t == ktm::PowerUsageTrend::Falling ? 0 : (t == ktm::PowerUsageTrend::Rising ? 2 : 1);
    };
    const int ra = rank(ta);
    const int rb = rank(tb);
    return (ra < rb) ? -1 : ((ra > rb) ? 1 : 0);
}

int cmp_proc_info_extra(const ktm::ProcessInfo* a, const ktm::ProcessInfo* b, ProcColId cid) {
    auto cmp_str = [](const std::string& x, const std::string& y) {
        return ktm::win::compare_strings_native(x, y);
    };
    switch (cid) {
        case ProcColId::Type:
            return (a->category < b->category) ? -1 : ((a->category > b->category) ? 1 : 0);
        case ProcColId::Publisher:   return cmp_str(a->publisher, b->publisher);
        case ProcColId::ImageName:   return cmp_str(a->name, b->name);
        case ProcColId::CommandLine: return cmp_str(a->command_line, b->command_line);
        case ProcColId::GpuEngine:   return cmp_str(a->gpu_engine, b->gpu_engine);
        case ProcColId::PowerUsage:
            return cmp_power_trend(a->power_usage, a->power_usage_trend, b->power_usage, b->power_usage_trend);
        default: return 0;
    }
}

std::string extract_cmdline_flag(const std::string& cmdline, const char* flag_prefix) {
    const std::string low = lower_copy(cmdline);
    const std::string needle = lower_copy(flag_prefix);
    const size_t pos = low.find(needle);
    if (pos == std::string::npos) return {};
    size_t start = pos + needle.size();
    if (start >= cmdline.size()) return {};
    if (cmdline[start] == '"') {
        ++start;
        size_t end = cmdline.find('"', start);
        return (end == std::string::npos) ? cmdline.substr(start) : cmdline.substr(start, end - start);
    }
    size_t end = start;
    while (end < cmdline.size() && cmdline[end] != ' ' && cmdline[end] != '\t' && cmdline[end] != '"') {
        ++end;
    }
    return cmdline.substr(start, end - start);
}

std::string format_child_process_name(
    const ktm::ProcessInfo* cp,
    const ktm::ProcessGroup* g,
    bool& out_use_host_icon) {
    out_use_host_icon = false;
    if (!cp) return {};
    if (!cp->work_unit_title.empty()) {
        return cp->work_unit_title;
    }
    const std::string low_exe = lower_copy(cp->name);
    if (low_exe == "msedgewebview2.exe") {
        // Exact WebView2WorkUnitSubMonitor::UpdateProcessDetailsFromCommandLine (sub_1400D56B0) 5-entry table:
        // Used when msedgewebview2.exe does not publish a Perflib v2 WorkUnit (e.g. SearchHost / 搜索 (7),
        // or crashpad-handler under workbuddy-switch / 网易UU远程).
        // Crashpad does NOT inherit the host app icon (keeps msedgewebview2.exe's own icon).
        const std::string ptype = lower_copy(extract_cmdline_flag(cp->command_line, "--type="));
        if (ptype == "crashpad-handler") {
            return "Crashpad";
        }
        out_use_host_icon = true;
        if (ptype == "gpu-process") {
            return KTMT("GPU Process");
        }
        if (ptype == "renderer") {
            return KTMT("Renderer");
        }
        if (ptype == "utility" ||
            lower_copy(cp->command_line).find("--embedded-browser-webview=1") != std::string::npos) {
            return KTMT("Utility");
        }
        return KTMT("Utility");
    }
    if (!cp->display_name.empty()) {
        return cp->display_name;
    }
    return cp->name;
}

bool has_svchost_s_flag(const std::string& low_cmd) noexcept {
    size_t pos = 0;
    while ((pos = low_cmd.find("-s", pos)) != std::string::npos) {
        const bool left_ok = (pos == 0 || low_cmd[pos - 1] == ' ' || low_cmd[pos - 1] == '\t');
        const size_t after = pos + 2;
        const bool right_ok = (after >= low_cmd.size() || low_cmd[after] == ' ' || low_cmd[after] == '\t');
        if (left_ok && right_ok) {
            return true;
        }
        pos = after;
    }
    return false;
}

std::string lookup_svchost_friendly_group_name(const std::string& low_grp, bool zh) {
    // Exact 33-entry s_TmFriendlyServiceGroupNames table from Windows 11 Taskmgr.exe (10.0.26100).
    // Each entry corresponds to a MUI string that already includes the "Service Host: " / "服务主机: " prefix.
    struct Entry {
        const char* key;
        const char* zh_label;
        const char* en_label;
    };
    static constexpr Entry kTable[] = {
        {"apphost", "IIS 应用程序主机帮助程序服务", "IIS Application Host Helper Service"},
        {"axinstsvgroup", "ActiveX 安装程序", "ActiveX Installer"},
        {"bthsvcs", "蓝牙支持", "Bluetooth Support"},
        {"dcomlaunch", "DCOM 服务器进程启动器", "DCOM Server Process Launcher"},
        {"defragsvc", "磁盘碎片整理程序", "Disk Defragmenter"},
        {"gpsvcgroup", "组策略", "Group Policy"},
        {"iissvcs", "Internet 信息服务", "Internet Information Services"},
        {"imgsvc", "Windows 图像采集(WIA)", "Windows Image Acquisition (WIA)"},
        {"localservice", "本地服务", "Local Service"},
        {"localserviceandnoimpersonation", "本地服务(无模拟)", "Local Service (No Impersonation)"},
        {"localservicenetworkrestricted", "本地服务(网络受限)", "Local Service (Network Restricted)"},
        {"localservicenonetwork", "本地服务(无网络)", "Local Service (No Network)"},
        {"localservicepeernet", "本地服务(对等网络)", "Local Service (Peer Networking)"},
        {"localsystemnetworkrestricted", "本地系统(网络受限)", "Local System (Network Restricted)"},
        {"netsvcs", "本地系统", "Local System"},
        {"networkservice", "网络服务", "Network Service"},
        {"networkserviceandnoimpersonation", "网络服务(无模拟)", "Network Service (No Impersonation)"},
        {"networkservicenetworkrestricted", "网络服务(网络受限)", "Network Service (Network Restricted)"},
        {"peerdist", "BranchCache", "BranchCache"},
        {"print", "打印机服务", "Print Spooler"},
        {"regsvc", "远程注册表", "Remote Registry"},
        {"rpcss", "远程过程调用", "Remote Procedure Call"},
        {"sdrsvc", "Windows 备份", "Windows Backup"},
        {"secsvcs", "Windows Defender", "Windows Defender"},
        {"swprv", "Microsoft 软件卷影副本提供程序", "Microsoft Software Shadow Copy Provider"},
        {"wbiosvcgroup", "Windows 生物识别", "Windows Biometric"},
        {"wcssvc", "Windows 颜色系统", "Windows Color System"},
        {"wersvcgroup", "Windows 错误报告", "Windows Error Reporting"},
        {"icservice", "虚拟机检测信号", "Hyper-V Heartbeat Service"},
        {"srmsvcs", "文件服务器资源管理器", "File Server Resource Manager"},
        {"unistacksvcgroup", "Unistack 服务组", "Unistack Service Group"},
        {"utcsvc", "UtcSvc", "UtcSvc"},
        {"wsappx", "Windows App 管理", "Windows App Management"},
    };
    for (const auto& e : kTable) {
        if (low_grp == e.key) {
            return zh ? e.zh_label : e.en_label;
        }
    }
    return {};
}

std::string format_svchost_group_title(
    const ktm::ProcessInfo* primary,
    const std::vector<const ktm::ServiceInfo*>& svcs) {
    if (!primary || svcs.empty()) return {};
    const std::string prefix = std::string(KTMT("Service Host")) + ": ";
    const std::string low_cmd = lower_copy(primary->command_line);

    // Path B (UpdateServiceDescription): svchost launched with "-s <ServiceName>"
    // uses the standalone "Service Host: " prefix + Service DisplayName.
    if (has_svchost_s_flag(low_cmd)) {
        const auto* s = svcs.front();
        std::string title = prefix + (!s->display_name.empty() ? s->display_name : s->name);
        if (svcs.size() > 1) {
            title += " (" + std::to_string(svcs.size()) + ")";
        }
        return title;
    }

    // Path A (AssignServiceHostFriendlyName): extract "-k <GroupName>" and look up
    // in the exact 33-entry s_TmFriendlyServiceGroupNames table.
    std::string grp;
    const size_t kpos = low_cmd.find(" -k ");
    if (kpos != std::string::npos) {
        size_t start = kpos + 4;
        while (start < primary->command_line.size() && primary->command_line[start] == ' ') ++start;
        size_t end = start;
        while (end < primary->command_line.size() && primary->command_line[end] != ' ' &&
               primary->command_line[end] != '\t' && primary->command_line[end] != '"') {
            ++end;
        }
        grp = primary->command_line.substr(start, end - start);
    }

    const auto cur_lang = ktm::i18n::language();
    const bool zh = (cur_lang == ktm::i18n::Language::ChineseSimplified ||
                     cur_lang == ktm::i18n::Language::ChineseTraditional);
    std::string title;
    if (!grp.empty()) {
        const std::string friendly = lookup_svchost_friendly_group_name(lower_copy(grp), zh);
        if (!friendly.empty()) {
            // Table hit: MUI string already includes "Service Host: " / "服务主机: ".
            title = prefix + friendly;
        } else {
            // Table miss (e.g., LocalServiceHttp, LocalServiceNoNetworkFirewall):
            // Native Taskmgr displays the raw group name WITHOUT "Service Host: " prefix.
            title = grp;
        }
    } else {
        // Fallback when command line is unavailable (e.g., non-elevated):
        const auto* s = svcs.front();
        title = prefix + (!s->display_name.empty() ? s->display_name : s->name);
    }

    if (svcs.size() > 1) {
        title += " (" + std::to_string(svcs.size()) + ")";
    }
    return title;
}

void build_group_cells(
    const ktm::ProcessGroup* g,
    const ktm::ProcessInfo* primary,
    const std::string& title_override,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    std::vector<std::string>& out_cells,
    std::vector<ktui::DataGridCellMeta>& out_meta) {
    std::string title = !title_override.empty() ? title_override : g->name;
    {
        bool all_ws = true;
        for (unsigned char ch : title) {
            if (ch > 0x20u) { all_ws = false; break; }
        }
        if (all_ws && primary && !primary->name.empty()) {
            title = primary->name;
        }
    }
    if (g->child_pids.size() > 1) {
        title += " (" + std::to_string(g->child_pids.size()) + ")";
    } else if (g->category == ktm::ProcessCategory::App && primary && primary->windows.size() > 1) {
        title += " (" + std::to_string(primary->windows.size()) + ")";
    }
    const bool is_fake_pid = (g->primary_pid <= 1 || g->primary_pid == 0xFFFFFFFEu);
    const bool is_pkg_agg =
        (g->group_key.rfind("pfn:", 0) == 0 || g->group_key.rfind("aumid:", 0) == 0);
    const bool is_aggregator = (g->child_pids.size() > 1 || is_pkg_agg);

    // Compact icon-only Status column (matching Win11 TaskMgr):
    // Not responding -> red alert circle, Efficiency mode -> green leaf, Suspended -> yellow pause circle.
    auto group_status_meta = [&]() -> ktui::DataGridCellMeta {
        if (g->any_not_responding) {
            return process_status_cell_meta(ktm::ProcessStatus::NotResponding, false, false);
        }
        if (g->any_efficiency_mode) {
            return process_status_cell_meta(ktm::ProcessStatus::Running, true, false);
        }
        if (g->any_suspended) {
            return process_status_cell_meta(ktm::ProcessStatus::Suspended, false, false);
        }
        return ktui::DataGridCellMeta{};
    };

    const double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                               ? (static_cast<double>(g->memory_bytes) * 100.0 /
                                  static_cast<double>(snap.performance.memory.total_physical_bytes))
                               : 0.0;

    out_cells.reserve(active_cols.size());
    out_meta.reserve(active_cols.size());
    for (size_t idx : active_cols) {
        switch (kProcCols[idx].id) {
            case ProcColId::Name:
                out_cells.push_back(title);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Pid: {
                out_cells.push_back((is_fake_pid || is_aggregator) ? "" : std::to_string(g->primary_pid));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            }
            case ProcColId::Type:
                out_cells.push_back(category_label(g->category));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Status:
                out_cells.push_back("");
                out_meta.push_back(group_status_meta());
                break;
            case ProcColId::Publisher:
                out_cells.push_back(primary ? primary->publisher : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::ImageName:
                out_cells.push_back(primary ? primary->name : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::CommandLine:
                out_cells.push_back(primary ? primary->command_line : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Cpu:
                out_cells.push_back(fmt_percent(g->cpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->cpu_percent)});
                break;
            case ProcColId::Memory:
                out_cells.push_back(fmt_bytes(g->memory_bytes));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)});
                break;
            case ProcColId::Disk:
                out_cells.push_back(fmt_rate_mb(g->disk_bytes_per_sec));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->disk_bytes_per_sec / (1024.0 * 1024.0) * 4.0)});
                break;
            case ProcColId::Network:
                out_cells.push_back(fmt_net_mbps(g->network_bytes_per_sec * 8.0));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)});
                break;
            case ProcColId::Gpu:
                out_cells.push_back(fmt_percent(g->gpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->gpu_percent)});
                break;
            case ProcColId::GpuEngine:
                out_cells.push_back(g->gpu_engine);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::PowerUsage:
                out_cells.push_back(power_usage_trend_label(g->power_usage, g->power_usage_trend));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
        }
    }
}

void build_process_cells(
    const ktm::ProcessInfo* p,
    const std::string& display_title,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    bool detailed_heat,
    std::vector<std::string>& out_cells,
    std::vector<ktui::DataGridCellMeta>& out_meta) {
    const double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                               ? (static_cast<double>(p->private_working_set_bytes) * 100.0 /
                                  static_cast<double>(snap.performance.memory.total_physical_bytes))
                               : 0.0;

    out_cells.reserve(active_cols.size());
    out_meta.reserve(active_cols.size());
    for (size_t idx : active_cols) {
        switch (kProcCols[idx].id) {
            case ProcColId::Name:
                out_cells.push_back(display_title);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Pid:
                out_cells.push_back(std::to_string(p->pid));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Type:
                out_cells.push_back(category_label(p->category));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Status:
                out_cells.push_back("");
                out_meta.push_back(process_status_cell_meta(p->status, p->is_efficiency_mode, false));
                break;
            case ProcColId::Publisher:
                out_cells.push_back(p->publisher);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::ImageName:
                out_cells.push_back(p->name);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::CommandLine:
                out_cells.push_back(p->command_line);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Cpu:
                out_cells.push_back(fmt_percent(p->cpu_percent));
                out_meta.push_back(p->pid == 0 ? ktui::DataGridCellMeta{} : ktui::DataGridCellMeta{.heat = heat_from_percent(p->cpu_percent)});
                break;
            case ProcColId::Memory:
                out_cells.push_back(fmt_bytes(p->private_working_set_bytes));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Disk:
                out_cells.push_back(fmt_rate_mb(p->disk_total_bytes_per_sec));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(p->disk_total_bytes_per_sec / (1024.0 * 1024.0) * 4.0)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Network:
                out_cells.push_back(fmt_net_mbps(p->network_bytes_per_sec * 8.0));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(p->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Gpu:
                out_cells.push_back(fmt_percent(p->gpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(p->gpu_percent)});
                break;
            case ProcColId::GpuEngine:
                out_cells.push_back(p->gpu_engine);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::PowerUsage:
                out_cells.push_back(power_usage_trend_label(p->power_usage, p->power_usage_trend));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
        }
    }
}

std::vector<ktui::DataGridRow> build_process_tree_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();
    state.proc_elevated_rows->clear();

    std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
    pid_map.reserve(snap.processes.size());
    for (const auto& p : snap.processes) {
        pid_map.emplace(p.pid, &p);
    }

    std::unordered_map<uint32_t, std::vector<const ktm::ServiceInfo*>> services_by_pid;
    for (const auto& svc : snap.services) {
        if (svc.pid > 4 && svc.state == ktm::ServiceState::Running) {
            services_by_pid[svc.pid].push_back(&svc);
        }
    }

    const bool has_sort = (sort_col >= 0 && static_cast<size_t>(sort_col) < active_cols.size() &&
                           sort_dir != ktui::DataGridSortDirection::None);
    const ProcColId sort_id = has_sort ? kProcCols[active_cols[static_cast<size_t>(sort_col)]].id : ProcColId::Name;
    const auto sort_enum = has_sort ? map_proc_col_id(sort_id) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto groups = ktm::SnapshotQuery::query_process_groups(
        snap, sort_enum, {state.search_query.get(), descending}, true);

    if (has_sort && needs_custom_group_sort(sort_id)) {
        std::stable_sort(groups.begin(), groups.end(), [&](const ktm::ProcessGroup* a, const ktm::ProcessGroup* b) {
            int ord = 0;
            if (sort_id == ProcColId::Type) {
                ord = (a->category < b->category) ? -1 : ((a->category > b->category) ? 1 : 0);
            } else if (sort_id == ProcColId::GpuEngine) {
                ord = ktm::win::compare_strings_native(a->gpu_engine, b->gpu_engine);
            } else if (sort_id == ProcColId::PowerUsage) {
                ord = cmp_power_trend(a->power_usage, a->power_usage_trend, b->power_usage, b->power_usage_trend);
            } else {
                auto ia = pid_map.find(a->primary_pid);
                auto ib = pid_map.find(b->primary_pid);
                if (ia != pid_map.end() && ib != pid_map.end()) {
                    ord = cmp_proc_info_extra(ia->second, ib->second, sort_id);
                }
            }
            if (ord == 0) return ktm::win::compare_strings_native(a->name, b->name) < 0;
            return descending ? (ord > 0) : (ord < 0);
        });
    }

    const bool hide_sys = state.hide_system_processes.get();
    std::vector<const ktm::ProcessGroup*> apps, bg, win_procs;
    for (const auto* g : groups) {
        if (hide_sys) {
            if (g->category == ktm::ProcessCategory::Windows ||
                g->primary_pid <= 4 || g->primary_pid == 0xFFFFFFFEu ||
                is_windows_system_path(g->primary_image_path)) {
                continue;
            }
            auto pit = pid_map.find(g->primary_pid);
            if (pit != pid_map.end() && is_windows_system_process(*pit->second)) {
                continue;
            }
        }
        if (g->category == ktm::ProcessCategory::App) apps.push_back(g);
        else if (g->category == ktm::ProcessCategory::Background) bg.push_back(g);
        else win_procs.push_back(g);
    }

    // Compute final display title for Windows processes (including "Service Host: <name>")
    // and third-party service wrappers (e.g., svc.exe / nssm.exe wrapping a named Windows service).
    auto trim_ws_str = [](const std::string& s) {
        size_t b = 0;
        while (b < s.size() && static_cast<unsigned char>(s[b]) <= 0x20u) ++b;
        size_t e = s.size();
        while (e > b && static_cast<unsigned char>(s[e - 1]) <= 0x20u) --e;
        return s.substr(b, e - b);
    };
    auto is_blank_or_exe_name = [&](const std::string& title, const std::string& exe_name) {
        const std::string t = lower_copy(trim_ws_str(title));
        if (t.empty()) return true;
        const std::string e = lower_copy(exe_name);
        if (t == e) return true;
        if (e.size() > 4 && e.rfind(".exe") == e.size() - 4 && t == e.substr(0, e.size() - 4)) return true;
        return false;
    };

    std::unordered_map<const ktm::ProcessGroup*, std::string> group_title_overrides;
    group_title_overrides.reserve(win_procs.size() + bg.size());
    auto populate_service_title_override = [&](const std::vector<const ktm::ProcessGroup*>& list) {
        for (const auto* g : list) {
            auto pit = pid_map.find(g->primary_pid);
            const ktm::ProcessInfo* primary = (pit != pid_map.end()) ? pit->second : nullptr;
            if (!primary) continue;
            auto sit = services_by_pid.find(primary->pid);
            if (sit == services_by_pid.end() || sit->second.empty()) continue;
            if (lower_copy(primary->name) == "svchost.exe") {
                group_title_overrides.emplace(g, format_svchost_group_title(primary, sit->second));
            } else if (sit->second.size() == 1 && is_blank_or_exe_name(g->name, primary->name)) {
                const auto* svc = sit->second[0];
                std::string svc_title = trim_ws_str(svc->display_name);
                if (svc_title.empty()) svc_title = trim_ws_str(svc->name);
                if (!svc_title.empty()) {
                    group_title_overrides.emplace(g, std::move(svc_title));
                }
            } else if (g->child_pids.size() == 1 && sit->second.size() > 1) {
                group_title_overrides.emplace(g, g->name + " (" + std::to_string(sit->second.size()) + ")");
            }
        }
    };
    populate_service_title_override(win_procs);
    populate_service_title_override(bg);

    if (!has_sort || sort_id == ProcColId::Name) {
        auto group_sort_title = [&](const ktm::ProcessGroup* g) -> const std::string& {
            auto it = group_title_overrides.find(g);
            return (it != group_title_overrides.end()) ? it->second : g->name;
        };
        auto sort_by_title = [&](std::vector<const ktm::ProcessGroup*>& list) {
            std::stable_sort(list.begin(), list.end(), [&](const ktm::ProcessGroup* a, const ktm::ProcessGroup* b) {
                const int ord = ktm::win::compare_strings_native(group_sort_title(a), group_sort_title(b));
                if (ord == 0) return false; // Preserve stable insertion order (TmListSorter::CompareWorker)
                return descending ? (ord > 0) : (ord < 0);
            });
        };
        sort_by_title(win_procs);
        sort_by_title(bg);
    }

    auto make_group_row = [&](const ktm::ProcessGroup* g, bool parent_expanded) -> ktui::DataGridRow {
        const ktm::ProcessInfo* primary = nullptr;
        if (auto pit = pid_map.find(g->primary_pid); pit != pid_map.end()) {
            primary = pit->second;
        }
        std::string title_override;
        if (auto tit = group_title_overrides.find(g); tit != group_title_overrides.end()) {
            title_override = tit->second;
        }
        std::vector<std::string> cells;
        std::vector<ktui::DataGridCellMeta> metas;
        build_group_cells(g, primary, title_override, snap, active_cols, cells, metas);
        std::string grp_id = "grp:" + g->group_key;
        if (!metas.empty()) {
            auto sig_meta = unsigned_binary_name_cell_meta(state, g->primary_image_path);
            if (sig_meta.text_color) metas[0].text_color = sig_meta.text_color;
            if (primary && primary->is_elevated && primary->integrity == ktm::IntegrityLevel::High) {
                metas[0].icon_svg = "M0 0";
                state.proc_elevated_rows->insert(grp_id);
            }
        }

        ktui::DataGridRow row(std::move(cells));
        row.id(grp_id);
        row.icon_svg("M0 0");
        if (primary && !primary->is_immersive_broker && !primary->package_full_name.empty()) {
            CachedRowIcon pico;
            const std::string pkey = primary->package_full_name + "|" + primary->aumid;
            pico.cache_key = 0xA000000000000000ULL ^ std::hash<std::string>{}(pkey);
            pico.image = state.engine.icon_cache().get_icon_for_package(
                primary->package_full_name, g->primary_image_path, primary->aumid);
            (*state.proc_row_icons)[grp_id] = std::move(pico);
        } else if (primary && lower_copy(primary->name) == "svchost.exe") {
            CachedRowIcon shico;
            shico.cache_key = 0xB000000000000001ULL;
            shico.image = state.engine.icon_cache().service_host_icon(false);
            (*state.proc_row_icons)[grp_id] = std::move(shico);
        } else {
            (*state.proc_row_icons)[grp_id] = resolve_row_icon_async(state.engine.icon_cache(), g->primary_image_path);
        }
        row.cell_meta(std::move(metas));

        if (parent_expanded) {
            state.proc_row_pids.push_back(g->primary_pid);
        }

        const bool is_packaged_aggregator =
            (g->group_key.rfind("pfn:", 0) == 0 || g->group_key.rfind("aumid:", 0) == 0);
        if (g->child_pids.size() > 1 || (is_packaged_aggregator && !g->child_pids.empty())) {
            const bool is_exp = state.expanded_groups.count(g->group_key) > 0;
            row.is_expanded(is_exp);
            struct ChildEntry {
                const ktm::ProcessInfo* proc = nullptr;
                std::string display_name;
                std::string status_str;
                bool use_host_icon = false;
            };
            std::vector<ChildEntry> child_entries;
            child_entries.reserve(g->child_pids.size());
            for (uint32_t cpid : g->child_pids) {
                auto it = pid_map.find(cpid);
                if (it == pid_map.end()) continue;
                ChildEntry ce;
                ce.proc = it->second;
                ce.display_name = format_child_process_name(ce.proc, g, ce.use_host_icon);
                ce.status_str = ce.proc->is_efficiency_mode
                                    ? KTMT("Efficiency mode")
                                    : (ce.proc->status == ktm::ProcessStatus::Running ? "" : proc_status_label(ce.proc->status));
                child_entries.push_back(std::move(ce));
            }

            // Exact Win11 Taskmgr _AtmUpdateApplicationsChildProcesses (0x14005345A..0x1400534B3) child sort:
            // - When Name Ascending (or default): Status Ascending (empty first, then Efficiency/Suspended), then Name Ascending.
            // - Otherwise: sort children by the active primary column & direction.
            auto cmp_status_str = [](const std::string& a, const std::string& b) -> int {
                if (a.empty() != b.empty()) return a.empty() ? -1 : 1;
                return ktm::win::compare_strings_native(a, b);
            };
            const bool name_asc_default = (!has_sort || (sort_id == ProcColId::Name && !descending));
            std::stable_sort(child_entries.begin(), child_entries.end(), [&](const ChildEntry& a, const ChildEntry& b) {
                if (name_asc_default) {
                    const int st_ord = cmp_status_str(a.status_str, b.status_str);
                    if (st_ord != 0) return st_ord < 0;
                    const int nm_ord = ktm::win::compare_strings_native(a.display_name, b.display_name);
                    if (nm_ord != 0) return nm_ord < 0;
                    return false; // Preserve stable insertion order (TmListSorter::CompareWorker)
                }
                int ord = 0;
                switch (sort_id) {
                    case ProcColId::Name:
                        ord = ktm::win::compare_strings_native(a.display_name, b.display_name);
                        break;
                    case ProcColId::Pid:
                        ord = (a.proc->pid < b.proc->pid) ? -1 : ((a.proc->pid > b.proc->pid) ? 1 : 0);
                        break;
                    case ProcColId::Status:
                        ord = cmp_status_str(a.status_str, b.status_str);
                        break;
                    case ProcColId::Cpu:
                        ord = (a.proc->cpu_percent < b.proc->cpu_percent) ? -1 : ((a.proc->cpu_percent > b.proc->cpu_percent) ? 1 : 0);
                        break;
                    case ProcColId::Memory:
                        ord = (a.proc->private_working_set_bytes < b.proc->private_working_set_bytes)
                                  ? -1
                                  : ((a.proc->private_working_set_bytes > b.proc->private_working_set_bytes) ? 1 : 0);
                        break;
                    case ProcColId::Disk:
                        ord = (a.proc->disk_total_bytes_per_sec < b.proc->disk_total_bytes_per_sec)
                                  ? -1
                                  : ((a.proc->disk_total_bytes_per_sec > b.proc->disk_total_bytes_per_sec) ? 1 : 0);
                        break;
                    case ProcColId::Network:
                        ord = (a.proc->network_bytes_per_sec < b.proc->network_bytes_per_sec)
                                  ? -1
                                  : ((a.proc->network_bytes_per_sec > b.proc->network_bytes_per_sec) ? 1 : 0);
                        break;
                    case ProcColId::Gpu:
                        ord = (a.proc->gpu_percent < b.proc->gpu_percent) ? -1 : ((a.proc->gpu_percent > b.proc->gpu_percent) ? 1 : 0);
                        break;
                    default:
                        ord = cmp_proc_info_extra(a.proc, b.proc, sort_id);
                        break;
                }
                if (ord == 0) {
                    const int nm_ord = ktm::win::compare_strings_native(a.display_name, b.display_name);
                    if (nm_ord != 0) return nm_ord < 0;
                    return false; // Preserve stable insertion order (TmListSorter::CompareWorker)
                }
                return descending ? (ord > 0) : (ord < 0);
            });

            std::vector<ktui::DataGridRow> children;
            children.reserve(child_entries.size());
            for (const auto& ce : child_entries) {
                const auto* cp = ce.proc;
                std::vector<std::string> ccells;
                std::vector<ktui::DataGridCellMeta> cmetas;
                build_process_cells(cp, ce.display_name, snap, active_cols, false, ccells, cmetas);
                std::string cid = "pid:" + std::to_string(cp->pid);
                if (!cmetas.empty()) {
                    auto sig_meta = unsigned_binary_name_cell_meta(state, cp->image_path);
                    if (sig_meta.text_color) cmetas[0].text_color = sig_meta.text_color;
                    if (cp->is_elevated && cp->integrity == ktm::IntegrityLevel::High) {
                        cmetas[0].icon_svg = "M0 0";
                        state.proc_elevated_rows->insert(cid);
                    }
                }

                ktui::DataGridRow crow(std::move(ccells));
                crow.id(cid);
                crow.icon_svg("M0 0");
                if (cp->work_unit_kind != 0) {
                    // Exact Win11 TaskMgr WebView2WorkUnitSubMonitor::AssignIconsToProcesses (0x14002E620):
                    // For msedgewebview2.exe hosted under a desktop app (e.g. workbuddy-switch, 网易UU远程,
                    // Clash Verge), Taskmgr overwrites the WorkUnit icon with CopyIcon(host_icon).
                    // Only msedge.exe (EdgeChromiumWorkUnitSubMonitor) keeps Taskmgr.exe's built-in WorkUnit icons.
                    if (lower_copy(cp->name) == "msedgewebview2.exe" &&
                        cp->package_full_name.empty() && !g->primary_image_path.empty()) {
                        (*state.proc_row_icons)[cid] = resolve_row_icon_async(state.engine.icon_cache(), g->primary_image_path);
                    } else {
                        const bool dark = state.is_dark.get();
                        CachedRowIcon wuico;
                        wuico.cache_key = 0xC000000000000000ULL ^ (static_cast<uint64_t>(cp->work_unit_kind) << 1) ^ (dark ? 1ULL : 0ULL);
                        wuico.image = state.engine.icon_cache().get_icon_for_work_unit(cp->work_unit_kind, cp->image_path, dark);
                        (*state.proc_row_icons)[cid] = std::move(wuico);
                    }
                } else if (cp->is_immersive && !cp->package_full_name.empty()) {
                    // Exact Win11 TaskMgr TmCheckImmersiveProcess (0x14005581C) + ResolveImageIcon:
                    // is_immersive is TRUE strictly for PROCESS_UICONTEXT_IMMERSIVE (uiContext == 1),
                    // naturally excluding desktop (0) and immersive broker (2, e.g. RuntimeBroker) processes
                    // with zero filename whitelisting.
                    CachedRowIcon pico;
                    const std::string pkey = cp->package_full_name + "|" + cp->aumid;
                    pico.cache_key = 0xA000000000000000ULL ^ std::hash<std::string>{}(pkey);
                    pico.image = state.engine.icon_cache().get_icon_for_package(
                        cp->package_full_name, cp->image_path, cp->aumid);
                    (*state.proc_row_icons)[cid] = std::move(pico);
                } else {
                    const std::string& icon_path =
                        (ce.use_host_icon && cp->package_full_name.empty() && !g->primary_image_path.empty())
                            ? g->primary_image_path
                            : cp->image_path;
                    (*state.proc_row_icons)[cid] = resolve_row_icon_async(state.engine.icon_cache(), icon_path);
                }
                crow.cell_meta(std::move(cmetas));
                children.push_back(std::move(crow));
                if (parent_expanded && is_exp) {
                    state.proc_row_pids.push_back(cp->pid);
                }
            }
            row.children(std::move(children));
        } else if (g->category == ktm::ProcessCategory::App && primary && !primary->windows.empty()) {
            // Single-process App with visible windows (e.g., File Explorer (7), Task Scheduler, etc.):
            // expandable to display each top-level window title & per-window icon, 1:1 with Win11 TaskMgr!
            const bool is_exp = state.expanded_groups.count(g->group_key) > 0;
            row.is_expanded(is_exp);
            std::vector<ktui::DataGridRow> children;
            children.reserve(primary->windows.size());
            for (size_t wi = 0; wi < primary->windows.size(); ++wi) {
                const auto& winfo = primary->windows[wi];
                std::vector<std::string> wcells(active_cols.size(), "");
                std::vector<ktui::DataGridCellMeta> wmetas(active_cols.size());
                for (size_t ci = 0; ci < active_cols.size(); ++ci) {
                    if (kProcCols[active_cols[ci]].id == ProcColId::Name) {
                        wcells[ci] = winfo.title;
                    } else if (kProcCols[active_cols[ci]].id == ProcColId::Status && !winfo.is_responding) {
                        wmetas[ci] = process_status_cell_meta(ktm::ProcessStatus::NotResponding, false, false);
                    }
                }
                ktui::DataGridRow wrow(std::move(wcells));
                std::string wid = "win:" + std::to_string(primary->pid) + ":" + std::to_string(winfo.hwnd);
                wrow.id(wid);
                wrow.icon_svg("M0 0");
                CachedRowIcon wico;
                wico.cache_key = 0x9000000000000000ULL ^ winfo.hwnd;
                wico.image = state.engine.icon_cache().get_icon_for_window(winfo.hwnd, primary->image_path);
                (*state.proc_row_icons)[wid] = std::move(wico);
                wrow.cell_meta(std::move(wmetas));
                children.push_back(std::move(wrow));
                if (parent_expanded && is_exp) {
                    state.proc_row_pids.push_back(primary->pid);
                }
            }
            row.children(std::move(children));
        } else if (primary) {
            // Exact Win11 TaskMgr behavior: any single-process host carrying >= 1 running Windows service
            // (svchost, lsass, AMD Crash Defender Service, Hyper-V, Everything service, MyClashHelperService,
            // Microsoft Office Click-to-Run, WPBT_with_NoLanDriver, etc.) expands to show its running services.
            auto sit = services_by_pid.find(primary->pid);
            if (sit != services_by_pid.end() && !sit->second.empty()) {
                const bool is_exp = state.expanded_groups.count(g->group_key) > 0;
                row.is_expanded(is_exp);
                // Exact Win11 Taskmgr _AtmUpdateApplicationsChildServices (0x140053C00):
                // When a process hosts multiple services, sort child services ascending by display name.
                auto sorted_svcs = sit->second;
                if (sorted_svcs.size() > 1) {
                    std::stable_sort(sorted_svcs.begin(), sorted_svcs.end(),
                        [](const ktm::ServiceInfo* a, const ktm::ServiceInfo* b) {
                            const std::string& na = !a->display_name.empty() ? a->display_name : a->name;
                            const std::string& nb = !b->display_name.empty() ? b->display_name : b->name;
                            return ktm::win::compare_strings_native(na, nb) < 0;
                        });
                }
                std::vector<ktui::DataGridRow> children;
                children.reserve(sorted_svcs.size());
                for (const auto* svc : sorted_svcs) {
                    std::vector<std::string> scells(active_cols.size(), "");
                    std::vector<ktui::DataGridCellMeta> smetas(active_cols.size());
                    for (size_t ci = 0; ci < active_cols.size(); ++ci) {
                        if (kProcCols[active_cols[ci]].id == ProcColId::Name) {
                            scells[ci] = !svc->display_name.empty() ? svc->display_name : svc->name;
                        }
                    }
                    ktui::DataGridRow srow(std::move(scells));
                    std::string sid = "svc:" + std::to_string(primary->pid) + ":" + svc->name;
                    srow.id(sid);
                    srow.icon_svg("M0 0");
                    CachedRowIcon sico;
                    sico.cache_key = 0xB000000000000002ULL;
                    sico.image = state.engine.icon_cache().service_icon(false);
                    (*state.proc_row_icons)[sid] = std::move(sico);
                    srow.cell_meta(std::move(smetas));
                    children.push_back(std::move(srow));
                    if (parent_expanded && is_exp) {
                        state.proc_row_pids.push_back(primary->pid);
                    }
                }
                row.children(std::move(children));
            }
        }

        return row;
    };

    std::vector<ktui::DataGridRow> roots;
    auto add_category = [&](const char* cat_id, const std::string& label,
                            ktui::Color accent,
                            const std::vector<const ktm::ProcessGroup*>& list) {
        if (list.empty()) return;
        const bool cat_expanded = (state.collapsed_categories.count(cat_id) == 0);

        ktm::ProcessGroup cat_sum;
        cat_sum.name = label;
        for (const auto* g : list) {
            cat_sum.cpu_percent += g->cpu_percent;
            cat_sum.memory_bytes += g->memory_bytes;
            cat_sum.disk_bytes_per_sec += g->disk_bytes_per_sec;
            cat_sum.network_bytes_per_sec += g->network_bytes_per_sec;
            cat_sum.gpu_percent += g->gpu_percent;
        }
        std::vector<std::string> hdr_cells;
        std::vector<ktui::DataGridCellMeta> hdr_metas;
        build_group_cells(&cat_sum, nullptr, label, snap, active_cols, hdr_cells, hdr_metas);
        for (size_t ci = 0; ci < active_cols.size() && ci < hdr_cells.size(); ++ci) {
            const ProcColId cid = kProcCols[active_cols[ci]].id;
            if (cid != ProcColId::Name && cid != ProcColId::Cpu && cid != ProcColId::Memory &&
                cid != ProcColId::Disk && cid != ProcColId::Network && cid != ProcColId::Gpu) {
                hdr_cells[ci].clear();
            }
        }

        ktui::DataGridRow cat(std::move(hdr_cells));
        cat.id(cat_id);
        cat.is_group_header(true);
        cat.group_badge(std::to_string(list.size()));
        cat.group_accent(accent);
        cat.is_expanded(cat_expanded);
        state.proc_row_pids.push_back(0);

        std::vector<ktui::DataGridRow> children;
        children.reserve(list.size());
        for (const auto* g : list) {
            children.push_back(make_group_row(g, cat_expanded));
        }
        cat.children(std::move(children));
        roots.push_back(std::move(cat));
    };

    add_category("cat:apps", KTMT("Apps"), ktui::Color{0, 0, 0, 0}, apps);
    add_category("cat:bg", KTMT("Background processes"), ktui::Color{0.58f, 0.64f, 0.72f, 1.0f}, bg);
    if (!state.hide_system_processes.get()) {
        add_category("cat:win", KTMT("Windows processes"), ktui::Color{0.96f, 0.62f, 0.04f, 1.0f}, win_procs);
    }

    return roots;
}

std::vector<ktui::DataGridRow> build_process_hierarchy_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();
    state.proc_elevated_rows->clear();

    const bool has_sort = (sort_col >= 0 && static_cast<size_t>(sort_col) < active_cols.size() &&
                           sort_dir != ktui::DataGridSortDirection::None);
    const ProcColId sort_id = has_sort ? kProcCols[active_cols[static_cast<size_t>(sort_col)]].id : ProcColId::Name;
    const auto sort_enum = has_sort ? map_proc_col_id(sort_id) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto filtered = ktm::SnapshotQuery::query_processes(
        snap, sort_enum, {state.search_query.get(), descending});

    if (state.hide_system_processes.get()) {
        filtered.erase(
            std::remove_if(filtered.begin(), filtered.end(), [](const ktm::ProcessInfo* p) {
                return is_windows_system_process(*p);
            }),
            filtered.end());
    }

    if (has_sort && needs_custom_group_sort(sort_id)) {
        std::stable_sort(filtered.begin(), filtered.end(), [&](const ktm::ProcessInfo* a, const ktm::ProcessInfo* b) {
            int ord = cmp_proc_info_extra(a, b, sort_id);
            if (ord == 0) return ktm::win::compare_strings_native(a->display_name, b->display_name) < 0;
            return descending ? (ord > 0) : (ord < 0);
        });
    }

    std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
    pid_map.reserve(filtered.size());
    for (const auto* p : filtered) pid_map.emplace(p->pid, p);

    std::unordered_map<uint32_t, std::vector<const ktm::ProcessInfo*>> children_map;
    std::vector<const ktm::ProcessInfo*> roots_p;
    for (const auto* p : filtered) {
        if (p->parent_pid != 0 && p->parent_pid != p->pid && pid_map.count(p->parent_pid) > 0) {
            children_map[p->parent_pid].push_back(p);
        } else {
            roots_p.push_back(p);
        }
    }

    std::unordered_set<uint32_t> visited;
    auto build_node = [&](auto&& self, const ktm::ProcessInfo* p, bool parent_visible) -> ktui::DataGridRow {
        visited.insert(p->pid);
        std::string title = p->display_name + " [" + std::to_string(p->pid) + "]";
        std::vector<std::string> cells;
        std::vector<ktui::DataGridCellMeta> metas;
        build_process_cells(p, title, snap, active_cols, true, cells, metas);
        std::string tid = "tree:" + std::to_string(p->pid);
        if (!metas.empty()) {
            auto sig_meta = unsigned_binary_name_cell_meta(state, p->image_path);
            if (sig_meta.text_color) metas[0].text_color = sig_meta.text_color;
            if (p->is_elevated && p->integrity == ktm::IntegrityLevel::High) {
                metas[0].icon_svg = "M0 0";
                state.proc_elevated_rows->insert(tid);
            }
        }

        ktui::DataGridRow row(std::move(cells));
        row.id(tid);
        row.icon_svg("M0 0");
        (*state.proc_row_icons)[tid] = resolve_row_icon_async(state.engine.icon_cache(), p->image_path);
        row.cell_meta(std::move(metas));

        if (parent_visible) {
            state.proc_row_pids.push_back(p->pid);
        }

        auto cit = children_map.find(p->pid);
        if (cit != children_map.end() && !cit->second.empty()) {
            const bool is_exp = (state.collapsed_tree_pids.count(p->pid) == 0);
            row.is_expanded(is_exp);
            std::vector<ktui::DataGridRow> kids;
            kids.reserve(cit->second.size());
            for (const auto* cp : cit->second) {
                if (visited.count(cp->pid) == 0) {
                    kids.push_back(self(self, cp, parent_visible && is_exp));
                }
            }
            if (!kids.empty()) row.children(std::move(kids));
        }
        return row;
    };

    std::vector<ktui::DataGridRow> out;
    out.reserve(roots_p.size());
    for (const auto* rp : roots_p) {
        if (visited.count(rp->pid) == 0) {
            out.push_back(build_node(build_node, rp, true));
        }
    }
    return out;
}

void show_select_proc_columns_dialog(UiAppState& state) {
    ensure_proc_cols_init(state);
    std::vector<std::string> titles;
    titles.reserve(kProcColCount);
    for (size_t i = 0; i < kProcColCount; ++i) {
        titles.push_back(KTMT(kProcCols[i].title));
    }
    show_select_columns_modal(
        state,
        KTMT("Select columns (Processes)"),
        KTMT("Choose the columns to show on the Processes page."),
        std::move(titles),
        state.proc_visible_cols,
        state.proc_cols_rev,
        [&state]() { ensure_proc_cols_init(state); },
        [&state]() {
            state.proc_visible_cols.clear();
            ensure_proc_cols_init(state);
        });
}

void sync_proc_layout_from_grid(UiAppState& state, ktui::RenderDataGrid& grid, const std::vector<size_t>& active_cols) {
    const auto& widths = grid.column_widths();
    if (widths.size() == active_cols.size()) {
        for (size_t i = 0; i < active_cols.size(); ++i) {
            state.proc_col_widths[active_cols[i]] = widths[i];
        }
    }
    const int cur_scol = grid.sorted_column();
    if (cur_scol >= 0 && static_cast<size_t>(cur_scol) < active_cols.size()) {
        state.proc_sort_col = static_cast<int>(kProcCols[active_cols[static_cast<size_t>(cur_scol)]].id);
    } else {
        state.proc_sort_col = -1;
    }
    state.proc_sort_dir = static_cast<int>(grid.sort_direction());
}

void update_processes_grid(UiAppState& state, ktui::RenderDataGrid& grid, bool allow_freeze) {
    if (!state.snapshot) return;
    ensure_proc_cols_init(state);

    const bool cols_changed = (state.proc_applied_cols_rev != state.proc_cols_rev);
    auto active_cols = active_proc_col_indices(state);
    if (!cols_changed) {
        sync_proc_layout_from_grid(state, grid, active_cols);
    } else {
        grid.set_columns(build_proc_grid_columns(state));
        state.proc_applied_cols_rev = state.proc_cols_rev;
        active_cols = active_proc_col_indices(state);
        int mapped_vis_col = -1;
        if (state.proc_sort_col >= 0) {
            for (size_t i = 0; i < active_cols.size(); ++i) {
                if (static_cast<int>(kProcCols[active_cols[i]].id) == state.proc_sort_col) {
                    mapped_vis_col = static_cast<int>(i);
                    break;
                }
            }
        }
        if (mapped_vis_col >= 0 && state.proc_sort_dir > 0 && state.proc_sort_dir <= 2) {
            grid.set_sort_state(mapped_vis_col, static_cast<ktui::DataGridSortDirection>(state.proc_sort_dir));
        }
    }

    const auto& snap = *state.snapshot;
    const auto& perf = snap.performance;

    double max_disk = 0.0;
    for (const auto& d : perf.disks) {
        if (d.active_time_percent > max_disk) max_disk = d.active_time_percent;
    }
    double max_gpu = 0.0;
    for (const auto& g : perf.gpus) {
        if (g.overall_utilization > max_gpu) max_gpu = g.overall_utilization;
    }
    double total_net_bps = 0.0;
    uint64_t total_link_bps = 0;
    for (const auto& n : perf.networks) {
        if (n.connected) {
            total_net_bps += (n.send_bps + n.recv_bps);
            total_link_bps += n.link_speed_bps;
        }
    }
    double net_pct = (total_link_bps > 0) ? std::min(100.0, total_net_bps * 100.0 / static_cast<double>(total_link_bps)) : 0.0;

    for (size_t i = 0; i < active_cols.size(); ++i) {
        switch (kProcCols[active_cols[i]].id) {
            case ProcColId::Cpu:     grid.update_column_summary(i, fmt_percent(perf.cpu.total_utilization, 0)); break;
            case ProcColId::Memory:  grid.update_column_summary(i, fmt_percent(perf.memory.utilization_percent, 0)); break;
            case ProcColId::Disk:    grid.update_column_summary(i, fmt_percent(max_disk, 0)); break;
            case ProcColId::Network: grid.update_column_summary(i, fmt_percent(net_pct, 0)); break;
            case ProcColId::Gpu:     grid.update_column_summary(i, fmt_percent(max_gpu, 0)); break;
            default: break;
        }
    }

    // Native Task Manager parity: holding Ctrl temporarily freezes row sorting and row additions/removals
    const bool has_pending_pick = (state.pending_select_proc_pid != 0);
    const bool ctrl_held = ktm::platform::is_ctrl_key_held();
    if (allow_freeze && ctrl_held && !cols_changed && !has_pending_pick && !state.proc_row_pids.empty()) {
        return;
    }

    std::string pick_primary_id;
    std::string pick_fallback_id;
    const uint32_t target_pick_pid = state.pending_select_proc_pid;
    if (target_pick_pid != 0) {
        const ktm::ProcessInfo* target_proc = nullptr;
        std::unordered_map<uint32_t, const ktm::ProcessInfo*> all_by_pid;
        all_by_pid.reserve(snap.processes.size());
        for (const auto& p : snap.processes) {
            all_by_pid.emplace(p.pid, &p);
            if (p.pid == target_pick_pid) target_proc = &p;
        }
        if (target_proc) {
            // If current search filter hides the picked process, clear it so the row is guaranteed visible
            const std::string q = lower_copy(state.search_query.get());
            if (!q.empty()) {
                const bool matched =
                    lower_copy(target_proc->display_name).find(q) != std::string::npos ||
                    lower_copy(target_proc->name).find(q) != std::string::npos ||
                    lower_copy(target_proc->publisher).find(q) != std::string::npos ||
                    lower_copy(target_proc->command_line).find(q) != std::string::npos ||
                    std::to_string(target_proc->pid).find(q) != std::string::npos;
                if (!matched) {
                    state.search_query.set("");
                }
            }

            if (state.proc_view_mode.get() == 1) {
                std::unordered_set<uint32_t> seen;
                uint32_t cur_pid = target_proc->parent_pid;
                while (cur_pid != 0 && seen.insert(cur_pid).second) {
                    state.collapsed_tree_pids.erase(cur_pid);
                    auto it = all_by_pid.find(cur_pid);
                    if (it == all_by_pid.end()) break;
                    cur_pid = it->second->parent_pid;
                }
                pick_primary_id = "tree:" + std::to_string(target_pick_pid);
            } else {
                for (const auto& g : snap.process_groups) {
                    bool in_group = (g.primary_pid == target_pick_pid);
                    if (!in_group) {
                        for (uint32_t cpid : g.child_pids) {
                            if (cpid == target_pick_pid) { in_group = true; break; }
                        }
                    }
                    if (!in_group) continue;

                    if (g.category == ktm::ProcessCategory::App) {
                        state.collapsed_categories.erase("cat:apps");
                    } else if (g.category == ktm::ProcessCategory::Background) {
                        state.collapsed_categories.erase("cat:bg");
                    } else {
                        state.collapsed_categories.erase("cat:win");
                    }

                    const bool is_packaged_aggregator =
                        (g.group_key.rfind("pfn:", 0) == 0 || g.group_key.rfind("aumid:", 0) == 0);
                    const bool has_children =
                        (g.child_pids.size() > 1 || (is_packaged_aggregator && !g.child_pids.empty()));
                    if (has_children) {
                        state.expanded_groups.insert(g.group_key);
                        pick_primary_id = "pid:" + std::to_string(target_pick_pid);
                        pick_fallback_id = "grp:" + g.group_key;
                    } else {
                        pick_primary_id = "grp:" + g.group_key;
                    }
                    break;
                }
            }
        }
    }

    if (state.proc_view_mode.get() == 1) {
        grid.set_tree_rows(build_process_hierarchy_rows(state, snap, active_cols, grid.sorted_column(), grid.sort_direction()));
    } else {
        grid.set_tree_rows(build_process_tree_rows(state, snap, active_cols, grid.sorted_column(), grid.sort_direction()));
    }

    if (target_pick_pid != 0) {
        bool selected = false;
        if (!pick_primary_id.empty()) {
            selected = grid.select_row_by_id(pick_primary_id, true);
        }
        if (!selected && !pick_fallback_id.empty()) {
            selected = grid.select_row_by_id(pick_fallback_id, true);
        }
        if (selected) {
            state.selected_proc_pid.set(target_pick_pid);
        }
        state.pending_select_proc_pid = 0;
    }
}

#if defined(_WIN32)
struct WindowPickHit {
    HWND hwnd = nullptr;
    RECT rect{};
    HWND cap_hwnd = nullptr;
    HWND hl_hwnd = nullptr;
    POINT pt{};
};

BOOL CALLBACK enum_pick_window_proc(HWND hwnd, LPARAM lparam) {
    auto* hit = reinterpret_cast<WindowPickHit*>(lparam);
    if (!hit || hwnd == hit->cap_hwnd || hwnd == hit->hl_hwnd) return TRUE;
    if (!::IsWindowVisible(hwnd) || ::IsIconic(hwnd)) return TRUE;

    DWORD cloaked = 0;
    if (SUCCEEDED(::DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    const LONG_PTR ex = ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_LAYERED) && (ex & WS_EX_TRANSPARENT)) {
        return TRUE;
    }

    RECT rc{};
    if (FAILED(::DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!::GetWindowRect(hwnd, &rc)) return TRUE;
    }
    if (rc.right <= rc.left || rc.bottom <= rc.top) return TRUE;
    if (!::PtInRect(&rc, hit->pt)) return TRUE;

    // Skip invisible Program Manager / desktop worker if another window wasn't hit yet only at the end
    hit->hwnd = hwnd;
    hit->rect = rc;
    return FALSE;
}

uint32_t resolve_picked_window_pid(HWND hwnd) {
    if (!hwnd || !::IsWindow(hwnd)) return 0;
    DWORD pid = 0;
    ::GetWindowThreadProcessId(hwnd, &pid);

    wchar_t cls[128] = {};
    if (::GetClassNameW(hwnd, cls, 128) > 0 && std::wcscmp(cls, L"ApplicationFrameWindow") == 0) {
        struct UwpChildCtx {
            DWORD host_pid = 0;
            DWORD core_pid = 0;
            DWORD any_child_pid = 0;
        } ctx{pid, 0, 0};

        ::EnumChildWindows(hwnd, [](HWND child, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<UwpChildCtx*>(lp);
            DWORD cpid = 0;
            ::GetWindowThreadProcessId(child, &cpid);
            if (cpid != 0 && cpid != c->host_pid) {
                wchar_t ccls[128] = {};
                if (::GetClassNameW(child, ccls, 128) > 0 && std::wcscmp(ccls, L"Windows.UI.Core.CoreWindow") == 0) {
                    c->core_pid = cpid;
                    return FALSE;
                }
                if (c->any_child_pid == 0) c->any_child_pid = cpid;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        if (ctx.core_pid != 0) return static_cast<uint32_t>(ctx.core_pid);
        if (ctx.any_child_pid != 0) return static_cast<uint32_t>(ctx.any_child_pid);
    }

    return static_cast<uint32_t>(pid);
}

struct WindowPickerSession {
    HWND cap_hwnd = nullptr;
    HWND hl_hwnd = nullptr;
    HWND hovered_hwnd = nullptr;
    RECT hovered_rect{};
    uint32_t picked_pid = 0;
    COLORREF border_color = RGB(96, 205, 255);
    bool done = false;
};

constexpr COLORREF kPickerColorKey = RGB(255, 0, 255);

LRESULT CALLBACK picker_highlight_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        auto* sess = reinterpret_cast<WindowPickerSession*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        PAINTSTRUCT ps{};
        HDC hdc = ::BeginPaint(hwnd, &ps);
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        HBRUSH key_br = ::CreateSolidBrush(kPickerColorKey);
        ::FillRect(hdc, &rc, key_br);
        ::DeleteObject(key_br);

        const COLORREF col = sess ? sess->border_color : RGB(96, 205, 255);
        HBRUSH border_br = ::CreateSolidBrush(col);
        constexpr int kThickness = 3;
        RECT top_r{rc.left, rc.top, rc.right, std::min(rc.bottom, rc.top + kThickness)};
        RECT bot_r{rc.left, std::max(rc.top, rc.bottom - kThickness), rc.right, rc.bottom};
        RECT left_r{rc.left, rc.top, std::min(rc.right, rc.left + kThickness), rc.bottom};
        RECT right_r{std::max(rc.left, rc.right - kThickness), rc.top, rc.right, rc.bottom};
        ::FillRect(hdc, &top_r, border_br);
        ::FillRect(hdc, &bot_r, border_br);
        ::FillRect(hdc, &left_r, border_br);
        ::FillRect(hdc, &right_r, border_br);
        ::DeleteObject(border_br);
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK picker_capture_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* sess = reinterpret_cast<WindowPickerSession*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_SETCURSOR:
            ::SetCursor(::LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        case WM_MOUSEMOVE: {
            if (!sess) return 0;
            POINT pt{};
            ::GetCursorPos(&pt);
            WindowPickHit hit{};
            hit.cap_hwnd = sess->cap_hwnd;
            hit.hl_hwnd = sess->hl_hwnd;
            hit.pt = pt;
            ::EnumWindows(enum_pick_window_proc, reinterpret_cast<LPARAM>(&hit));
            if (hit.hwnd != sess->hovered_hwnd ||
                !::EqualRect(&hit.rect, &sess->hovered_rect)) {
                sess->hovered_hwnd = hit.hwnd;
                sess->hovered_rect = hit.rect;
                if (hit.hwnd && sess->hl_hwnd) {
                    const int w = hit.rect.right - hit.rect.left;
                    const int h = hit.rect.bottom - hit.rect.top;
                    ::SetWindowPos(sess->hl_hwnd, HWND_TOPMOST,
                                   hit.rect.left, hit.rect.top, w, h,
                                   SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    ::InvalidateRect(sess->hl_hwnd, nullptr, TRUE);
                } else if (sess->hl_hwnd) {
                    ::ShowWindow(sess->hl_hwnd, SW_HIDE);
                }
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (sess) {
                POINT pt{};
                ::GetCursorPos(&pt);
                WindowPickHit hit{};
                hit.cap_hwnd = sess->cap_hwnd;
                hit.hl_hwnd = sess->hl_hwnd;
                hit.pt = pt;
                ::EnumWindows(enum_pick_window_proc, reinterpret_cast<LPARAM>(&hit));
                if (hit.hwnd) {
                    sess->picked_pid = resolve_picked_window_pid(hit.hwnd);
                }
                sess->done = true;
                ::PostQuitMessage(0);
            }
            return 0;
        }
        case WM_RBUTTONDOWN:
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED: {
            if (sess && !sess->done) {
                sess->picked_pid = 0;
                sess->done = true;
                ::PostQuitMessage(0);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (wp == VK_ESCAPE && sess && !sess->done) {
                sess->picked_pid = 0;
                sess->done = true;
                ::PostQuitMessage(0);
            }
            return 0;
        }
        default:
            return ::DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void start_window_picker(UiAppState& state) {
    if (state.window_picker_active.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    HWND main_hwnd = nullptr;
    if (state.window && state.window->platform_window()) {
        main_hwnd = static_cast<HWND>(state.window->platform_window()->get_native_handle());
    }
    const bool was_maximized = (main_hwnd && ::IsWindow(main_hwnd) && ::IsZoomed(main_hwnd));
    if (main_hwnd && ::IsWindow(main_hwnd)) {
        ::ShowWindow(main_hwnd, SW_HIDE);
    }
    const bool is_dark = state.is_dark.get();
    auto st = state.shared_from_this();

    std::thread([st, main_hwnd, was_maximized, is_dark]() {
        const HINSTANCE hinst = ::GetModuleHandleW(nullptr);
        static constexpr const wchar_t* kCapClass = L"KTM_WindowPickerCapture";
        static constexpr const wchar_t* kHlClass = L"KTM_WindowPickerHighlight";

        static std::once_flag s_reg_once;
        std::call_once(s_reg_once, [hinst]() {
            WNDCLASSEXW wc_cap{};
            wc_cap.cbSize = sizeof(wc_cap);
            wc_cap.lpfnWndProc = picker_capture_wndproc;
            wc_cap.hInstance = hinst;
            wc_cap.hCursor = ::LoadCursorW(nullptr, IDC_CROSS);
            wc_cap.lpszClassName = kCapClass;
            ::RegisterClassExW(&wc_cap);

            WNDCLASSEXW wc_hl{};
            wc_hl.cbSize = sizeof(wc_hl);
            wc_hl.lpfnWndProc = picker_highlight_wndproc;
            wc_hl.hInstance = hinst;
            wc_hl.lpszClassName = kHlClass;
            ::RegisterClassExW(&wc_hl);
        });

        WindowPickerSession sess{};
        sess.border_color = is_dark ? RGB(96, 205, 255) : RGB(0, 120, 212);

        const int vx = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = std::max(1, ::GetSystemMetrics(SM_CXVIRTUALSCREEN));
        const int vh = std::max(1, ::GetSystemMetrics(SM_CYVIRTUALSCREEN));

        sess.hl_hwnd = ::CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
            kHlClass, L"", WS_POPUP,
            0, 0, 1, 1,
            nullptr, nullptr, hinst, nullptr);
        if (sess.hl_hwnd) {
            ::SetWindowLongPtrW(sess.hl_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&sess));
            ::SetLayeredWindowAttributes(sess.hl_hwnd, kPickerColorKey, 0, LWA_COLORKEY);
        }

        sess.cap_hwnd = ::CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kCapClass, L"", WS_POPUP,
            vx, vy, vw, vh,
            nullptr, nullptr, hinst, nullptr);
        if (sess.cap_hwnd) {
            ::SetWindowLongPtrW(sess.cap_hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&sess));
            ::SetLayeredWindowAttributes(sess.cap_hwnd, 0, 1, LWA_ALPHA);
            ::ShowWindow(sess.cap_hwnd, SW_SHOW);
            ::SetForegroundWindow(sess.cap_hwnd);
            ::SetFocus(sess.cap_hwnd);
            ::SetCapture(sess.cap_hwnd);
            ::SetCursor(::LoadCursorW(nullptr, IDC_CROSS));

            MSG msg{};
            while (!sess.done && ::GetMessageW(&msg, nullptr, 0, 0) > 0) {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }

            if (::GetCapture() == sess.cap_hwnd) {
                ::ReleaseCapture();
            }
            ::DestroyWindow(sess.cap_hwnd);
            sess.cap_hwnd = nullptr;
        }
        if (sess.hl_hwnd) {
            ::DestroyWindow(sess.hl_hwnd);
            sess.hl_hwnd = nullptr;
        }

        const uint32_t picked = sess.picked_pid;
        st->window_picker_active.store(false, std::memory_order_release);

        st->post_to_ui([st, main_hwnd, was_maximized, picked]() {
            if (main_hwnd && ::IsWindow(main_hwnd)) {
                ::ShowWindow(main_hwnd, was_maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
                ktm::win32_tray::activate_window_foreground(main_hwnd);
            }
            if (picked != 0) {
                st->pending_select_proc_pid = picked;
                if (st->nav_selected.get() != "processes") {
                    st->nav_selected.set("processes");
                }
                st->rev.set(st->rev.get() + 1);
            }
        });
    }).detach();
}
#else
void start_window_picker(UiAppState&) {
    ktui::Toast("Window picker is only available in the native Windows app.")
        .title(KTMT("Pick window to locate process"))
        .severity(ktui::ToastSeverity::Warning)
        .show();
}
#endif

} // namespace

ktui::WidgetPtr build_processes_page(UiAppState& state) {
    ensure_proc_cols_init(state);
    state.proc_applied_cols_rev = state.proc_cols_rev;

    auto grid_ptr = std::make_shared<ktui::RenderDataGrid*>(nullptr);
    auto grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns(build_proc_grid_columns(state))
        .row_height(density_row_height(state))
        .tabular_nums(true)
        .show_border(false)
        .style(RealIconDataGridStyle(
            state.proc_row_icons,
            nullptr,
            state.proc_elevated_rows,
            CachedRowIcon{0xB000000000000010ULL, state.engine.icon_cache().uac_shield_icon(false)}))
        .on_row_selected([&state, grid_ptr](size_t idx) {
            if (auto* g = *grid_ptr; g && idx < g->row_visuals().size()) {
                const std::string& rid = g->row_visuals()[idx].row_id;
                if (rid.rfind("cat:", 0) == 0) {
                    state.selected_proc_pid.set(0);
                    return;
                }
                if (rid.rfind("pid:", 0) == 0 || rid.rfind("win:", 0) == 0 || rid.rfind("svc:", 0) == 0) {
                    state.selected_proc_pid.set(static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10)));
                    return;
                }
                if (rid.rfind("tree:", 0) == 0) {
                    state.selected_proc_pid.set(static_cast<uint32_t>(std::strtoul(rid.c_str() + 5, nullptr, 10)));
                    return;
                }
                if (rid.rfind("grp:", 0) == 0 && state.snapshot) {
                    const std::string gkey = rid.substr(4);
                    for (const auto& grp : state.snapshot->process_groups) {
                        if (grp.group_key == gkey) {
                            state.selected_proc_pid.set(grp.primary_pid);
                            return;
                        }
                    }
                }
            }
            if (idx < state.proc_row_pids.size()) {
                state.selected_proc_pid.set(state.proc_row_pids[idx]);
            }
        })
        .on_row_expanded([&state](const std::string& row_id, bool expanded) {
            if (row_id.rfind("cat:", 0) == 0) {
                if (expanded) state.collapsed_categories.erase(row_id);
                else state.collapsed_categories.insert(row_id);
            } else if (row_id.rfind("grp:", 0) == 0) {
                std::string gkey = row_id.substr(4);
                if (expanded) state.expanded_groups.insert(gkey);
                else state.expanded_groups.erase(gkey);
            } else if (row_id.rfind("tree:", 0) == 0) {
                uint32_t tpid = static_cast<uint32_t>(std::strtoul(row_id.c_str() + 5, nullptr, 10));
                if (expanded) state.collapsed_tree_pids.erase(tpid);
                else state.collapsed_tree_pids.insert(tpid);
            }
        })
        .header_context_menu_builder([&state](const ktui::DataGridHeaderContextMenuEvent&) -> std::vector<ktui::MenuFlyoutItem> {
            ensure_proc_cols_init(state);
            std::vector<ktui::MenuFlyoutItem> items;
            for (size_t i = 1; i < kProcColCount; ++i) {
                const bool on = state.proc_visible_cols[i];
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT(kProcCols[i].title))
                        .is_checkable(true)
                        .checked(on)
                        .on_click([&state, i, on]() {
                            state.proc_visible_cols[i] = !on;
                            ++state.proc_cols_rev;
                            state.rev.set(state.rev.get() + 1);
                            save_ui_config(state);
                        }));
            }
            items.push_back(ktui::MenuFlyoutItem::separator());
            append_column_header_menu_actions(
                items,
                [&state]() { show_select_proc_columns_dialog(state); },
                [&state]() {
                    state.proc_visible_cols.clear();
                    state.proc_col_widths.clear();
                    ensure_proc_cols_init(state);
                    ++state.proc_cols_rev;
                    state.rev.set(state.rev.get() + 1);
                    save_ui_config(state);
                });
            return items;
        })
        .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            if (!state.snapshot) return {};
            uint32_t pid = 0;
            bool resolved_from_row = false;
            if (ev.grid && ev.orig_row >= 0 &&
                static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                if (rid.rfind("cat:", 0) == 0) {
                    return {};
                } else if (rid.rfind("pid:", 0) == 0) {
                    pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10));
                    resolved_from_row = true;
                } else if (rid.rfind("tree:", 0) == 0) {
                    pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 5, nullptr, 10));
                    resolved_from_row = true;
                } else if (rid.rfind("win:", 0) == 0 || rid.rfind("svc:", 0) == 0) {
                    pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10));
                    resolved_from_row = true;
                } else if (rid.rfind("grp:", 0) == 0) {
                    const std::string gkey = rid.substr(4);
                    for (const auto& g : state.snapshot->process_groups) {
                        if (g.group_key == gkey) {
                            pid = g.primary_pid;
                            resolved_from_row = true;
                            break;
                        }
                    }
                }
            }
            if (!resolved_from_row) {
                if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.proc_row_pids.size()) {
                    pid = state.proc_row_pids[static_cast<size_t>(ev.vis_row)];
                } else {
                    return {};
                }
            }
            state.selected_proc_pid.set(pid);
            if (pid == 0) {
                return {};
            }
            const auto* proc = ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid);
            std::string pname = proc ? proc->name : ("PID " + std::to_string(pid));
            std::string ppath = proc ? proc->image_path : "";
            bool is_eff = proc ? proc->is_efficiency_mode : false;
            bool is_suspended = (proc && proc->status == ktm::ProcessStatus::Suspended);
            uint64_t hwnd = (proc && !proc->windows.empty()) ? proc->windows.front().hwnd : 0;

            std::vector<ktui::MenuFlyoutItem> items;

            // 1. Window actions (top, when the process owns a visible window)
            if (hwnd != 0) {
                auto win_item = [hwnd](const char* label, const char* icon, const char* status_title,
                                       ktm::Status (*fn)(uint64_t)) {
                    return ktui::MenuFlyoutItem(label).svg(icon).on_click([hwnd, status_title, fn]() {
                        notify_status(status_title, fn(hwnd));
                    });
                };
                items.push_back(ktui::MenuFlyoutItem(KTMT("Switch to"))
                    .svg(menu_icons::kWindowSwitch)
                    .sub_items({
                        win_item(KTMT("Switch to"), menu_icons::kWindowSwitch, KTMT("Switch to window"), ktm::ProcessController::switch_to_window),
                        win_item(KTMT("Bring to front"), menu_icons::kBringFront, KTMT("Bring to front"), ktm::ProcessController::bring_to_front),
                        ktui::MenuFlyoutItem::separator(),
                        win_item(KTMT("Minimize"), menu_icons::kMinimize, KTMT("Minimize window"), ktm::ProcessController::minimize_window),
                        win_item(KTMT("Maximize"), menu_icons::kMaximize, KTMT("Maximize window"), ktm::ProcessController::maximize_window),
                        ktui::MenuFlyoutItem::separator(),
                        win_item(KTMT("Close"), menu_icons::kClose, KTMT("Close window"), ktm::ProcessController::close_window)
                    }));
                items.push_back(ktui::MenuFlyoutItem::separator());
            }

            // 2. Process lifecycle & execution state control
            append_proc_terminate_items(items, pid);
            items.push_back(ktui::MenuFlyoutItem(KTMT("Restart"))
                .svg(menu_icons::kRestart)
                .on_click([pid]() {
                    auto r = ktm::ProcessController::restart_process(pid);
                    notify_status(KTMT("Restart process"), r.status);
                }));
            if (is_suspended) {
                items.push_back(ktui::MenuFlyoutItem(KTMT("Resume process"))
                    .svg(menu_icons::kPlay)
                    .on_click([pid]() {
                        notify_status(KTMT("Resume process"), ktm::ProcessController::resume_process(pid));
                    }));
            } else {
                items.push_back(ktui::MenuFlyoutItem(KTMT("Suspend process"))
                    .svg(menu_icons::kPause)
                    .on_click([pid]() {
                        notify_status(KTMT("Suspend process"), ktm::ProcessController::suspend_process(pid));
                    }));
            }
            items.push_back(make_proc_efficiency_item(pid, is_eff));
            items.push_back(make_proc_priority_cores_item(
                state, pid, proc ? proc->priority : ktm::ProcessPriority::Unknown));

            // 3. Diagnostics & monitoring
            items.push_back(ktui::MenuFlyoutItem::separator());
            append_proc_inspect_items(items, state, pid);
            items.push_back(make_proc_dump_item(pid, pname, KTMT("Create memory dump")));
            {
                std::string lp = pname;
                for (char& ch : lp) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if ((lp == "vmmem" || lp == "vmmem.exe" || lp == "vmmemwsl" || lp == "vmmemwsl.exe") &&
                    state.wsl_nav_visible.get()) {
                    std::string first_distro;
                    for (const auto& d : state.wsl_distros) {
                        if (d.version == 2 && d.is_running) { first_distro = d.name; break; }
                    }
                    items.push_back(ktui::MenuFlyoutItem::separator());
                    if (!first_distro.empty()) {
                        items.push_back(ktui::MenuFlyoutItem(KTMT("View WSL 2 processes"))
                            .svg(menu_icons::kInspector)
                            .on_click([&state, first_distro]() {
                                state.nav_selected.set("wsl:" + first_distro);
                            }));
                    }
                    if (ktm::SystemController::is_elevated()) {
                        items.push_back(ktui::MenuFlyoutItem(KTMT("Drop WSL page cache"))
                            .on_click([&state]() {
                                notify_status(KTMT("Drop WSL page cache"), state.wsl_manager.drop_caches());
                            }));
                    }
                    items.push_back(ktui::MenuFlyoutItem(KTMT("Shutdown all WSL"))
                        .svg(menu_icons::kEndTask)
                        .on_click([&state]() {
                            notify_status(KTMT("Shutdown all WSL"), ktm::WslManager::shutdown_all());
                            state.wsl_manager.disconnect();
                        }));
                }
            }

            // 4. Navigation & file lookup
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(make_proc_go_to_details_item(state, pid));
            items.push_back(make_proc_open_location_item(ppath));
            items.push_back(make_proc_copy_item(proc, pid));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Search online"))
                .svg(menu_icons::kSearch)
                .on_click([pname]() {
                    ktm::SystemController::search_online(pname);
                }));

            // 5. Properties (always at bottom)
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(make_proc_properties_item(ppath));
            return items;
        });
    struct ProcBindGuard {
        bool initialized = false;
        uint64_t rev = 0;
        int view_mode = -1;
        bool hide_sys = false;
        std::string query;
        uint64_t cols_rev = 0;
    };
    auto bind_guard = std::make_shared<ProcBindGuard>();
    auto refresh_if_needed = [&state, grid_ptr, bind_guard](ktui::RenderDataGrid& n, bool allow_freeze) {
        *grid_ptr = &n;
        const uint64_t cur_rev = state.rev.get();
        const int cur_vm = state.proc_view_mode.get();
        const bool cur_hs = state.hide_system_processes.get();
        const std::string& cur_q = state.search_query.get();
        const uint64_t cur_cols = state.proc_cols_rev;
        if (bind_guard->initialized &&
            state.pending_select_proc_pid == 0 &&
            bind_guard->rev == cur_rev &&
            bind_guard->view_mode == cur_vm &&
            bind_guard->hide_sys == cur_hs &&
            bind_guard->query == cur_q &&
            bind_guard->cols_rev == cur_cols) {
            return;
        }
        bind_guard->initialized = true;
        bind_guard->rev = cur_rev;
        bind_guard->view_mode = cur_vm;
        bind_guard->hide_sys = cur_hs;
        bind_guard->query = cur_q;
        bind_guard->cols_rev = cur_cols;
        update_processes_grid(state, n, allow_freeze);
    };
    grid
        .bind(state.rev, [refresh_if_needed](ktui::RenderDataGrid& n, uint64_t) {
            refresh_if_needed(n, true);
        })
        .bind(state.proc_view_mode, [refresh_if_needed](ktui::RenderDataGrid& n, int) {
            refresh_if_needed(n, false);
        })
        .bind(state.hide_system_processes, [refresh_if_needed](ktui::RenderDataGrid& n, bool) {
            refresh_if_needed(n, false);
        })
        .bind(state.search_query, [refresh_if_needed](ktui::RenderDataGrid& n, const std::string&) {
            refresh_if_needed(n, false);
        });

    auto view_mode_seg = ktui::Tooltip(
        KTMT("View mode: Grouped by app / Process tree"),
        ktui::SegmentedControl({
            ktui::SegmentedItem("", menu_icons::kViewGrouped),
            ktui::SegmentedItem("", menu_icons::kProcessTree),
        })
        .selected_index(state.proc_view_mode.get())
        .width(76.0f)
        .on_change([&state](int idx) {
            state.proc_view_mode.set(idx);
        })
        .bind(state.proc_view_mode, [](ktui::RenderSegmentedControl& sc, int vm) {
            sc.set_selected_index(vm);
        })
    );

    auto pick_win_btn = ktui::Tooltip(
        KTMT("Pick window to locate process"),
        ktui::Button("")
            .svg_path(menu_icons::kPickWindow)
            .variant(ktui::ButtonVariant::Subtle)
            .size(ktui::ButtonSize::Compact)
            .height(32.0f)
            .padding(ktui::EdgeInsets(0.0f, 8.0f))
            .corner_radius(6.0f)
            .on_click([&state]() {
                start_window_picker(state);
            })
    );

    auto hide_sys_btn = ktui::Tooltip(
        KTMT("Hide Windows system processes"),
        ktui::Button("")
            .svg_path(menu_icons::kHideSystem)
            .variant(state.hide_system_processes.get() ? ktui::ButtonVariant::Accent : ktui::ButtonVariant::Subtle)
            .size(ktui::ButtonSize::Compact)
            .height(32.0f)
            .padding(ktui::EdgeInsets(0.0f, 8.0f))
            .corner_radius(6.0f)
            .on_click([&state]() {
                state.hide_system_processes.set(!state.hide_system_processes.get());
            })
            .bind(state.hide_system_processes, [](ktui::RenderButton& b, bool on) {
                b.set_variant(on ? ktui::ButtonVariant::Accent : ktui::ButtonVariant::Subtle);
            })
    );

    auto cmd_bar = ktui::Box {
        ktui::HStack {
            ktui::Spacer(),
            std::move(pick_win_btn),
            std::move(view_mode_seg),
            std::move(hide_sys_btn)
        }
        .align_items(ktui::AlignItems::Center)
        .spacing(6.0f)
    }
    .padding(ktui::EdgeInsets(6.0f, 10.0f, 4.0f, 10.0f));

    return ktui::VStack {
        std::move(cmd_bar),
        ktui::Expanded { std::move(grid) }
    }
    .align_items(ktui::AlignItems::Stretch)
    .spacing(0.0f);
}

} // namespace ktm::ui
