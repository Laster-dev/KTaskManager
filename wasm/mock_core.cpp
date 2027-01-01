// Simulated cross-platform data & controller layer for running the REAL KTaskManager UI
// (ui/main.cpp + ui/ui_state.cpp + ui/page_*.cpp) natively inside WebAssembly.

#include "ktm/config.hpp"
#include "ktm/connection_collector.hpp"
#include "ktm/controllers.hpp"
#include "ktm/engine.hpp"
#include "ktm/i18n.hpp"
#include "ktm/icon_cache.hpp"
#include "ktm/models.hpp"
#include "ktm/platform_hooks.hpp"
#include "ktm/process_etw_monitor.hpp"
#include "ktm/signature_cache.hpp"
#include "ktm/updater.hpp"
#include "ktm/win_utils.hpp"
#include "ktm/wsl_manager.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

namespace ktm {

#if defined(__EMSCRIPTEN__)
EM_JS(void, ktm_mock_copy_clipboard, (const char* utf8), {
    try {
        var s = UTF8ToString(utf8);
        if (navigator.clipboard && navigator.clipboard.writeText) {
            navigator.clipboard.writeText(s);
        }
    } catch (_) {}
});
#endif

namespace platform {

bool copy_text_to_clipboard(const std::string& utf8_text) {
    if (utf8_text.empty()) return false;
#if defined(__EMSCRIPTEN__)
    ktm_mock_copy_clipboard(utf8_text.c_str());
    return true;
#else
    return false;
#endif
}

std::vector<std::string> enumerate_system_font_families() {
    return {"Segoe UI", "Microsoft YaHei UI", "Cascadia Code", "Consolas"};
}

bool system_prefers_dark_theme() noexcept { return true; }
bool is_ctrl_key_held() noexcept { return false; }
void open_system_uri(const std::string&) {}
void trim_current_process_memory() noexcept {}
std::string current_executable_path() { return "C:\\Tools\\KTaskManager-windows-x64.exe"; }
std::string default_service_icon_path() { return "C:\\Windows\\System32\\filemgmt.dll"; }
std::string native_task_manager_icon_path() { return "C:\\Windows\\System32\\Taskmgr.exe"; }
bool relaunch_current_executable() { return false; }

} // namespace platform

// ==================== ktm::win pure C++20 helpers ====================
namespace win {

std::string wide_to_utf8(const wchar_t* wstr, int len) {
    if (!wstr) return {};
    std::string out;
    for (int i = 0; (len < 0 ? wstr[i] != L'\0' : i < len); ++i) {
        uint32_t cp = static_cast<uint32_t>(wstr[i]);
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string wide_to_utf8(const std::wstring& wstr) {
    return wide_to_utf8(wstr.c_str(), static_cast<int>(wstr.size()));
}

std::wstring utf8_to_wide(const std::string& str) {
    std::wstring out;
    out.reserve(str.size());
    for (unsigned char c : str) {
        out.push_back(static_cast<wchar_t>(c));
    }
    return out;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string trim_ascii(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

int compare_strings_native(const std::string& a, const std::string& b) noexcept {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (a.size() != b.size()) return (a.size() < b.size()) ? -1 : 1;
    return 0;
}

bool is_process_elevated() noexcept { return true; }
bool enable_debug_privilege() noexcept { return true; }

uint64_t now_monotonic_ms() noexcept {
    static const auto t0 = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count());
}

uint64_t now_filetime_100ns() noexcept {
    return 133794000000000000ULL + now_monotonic_ms() * 10000ULL;
}

FileVersionStrings query_file_version_strings(const std::wstring&) { return {}; }

std::string extract_filename(const std::string& path) {
    const auto pos = path.find_last_of("\\/");
    return (pos == std::string::npos) ? path : path.substr(pos + 1);
}

} // namespace win

// ==================== Shared Mock World State ====================
namespace {

struct MockWorld {
    uint32_t rng = 0x2468ACE1u;
    uint64_t seq = 0;
    uint64_t uptime_sec = 14820;
    uint64_t app_history_reset_ft = 0;

    std::vector<ProcessInfo> procs;
    std::unordered_map<uint32_t, double> base_cpu;
    std::unordered_map<uint32_t, ProcessIoPriority> io_prio;
    std::unordered_map<uint32_t, uint32_t> mem_prio;
    std::unordered_map<uint32_t, uint64_t> affinity;
    std::vector<ServiceInfo> services;
    std::vector<StartupAppInfo> startups;
    std::vector<AppHistoryEntry> app_history;
    std::vector<NetworkConnectionInfo> conns;
    std::vector<SystemController::PowerPlanInfo> power_plans;
    std::vector<std::string> run_mru;
    bool replace_taskmgr = false;
    bool file_lock_ctx = false;

    PerformanceSnapshot perf{};
    bool initialized = false;

    double rand01() {
        uint32_t x = rng;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng = x;
        return static_cast<double>(x & 0xFFFFu) / 65535.0;
    }

    void push_ring(std::vector<double>& v, double val) {
        if (v.size() >= 60) v.erase(v.begin());
        v.push_back(val);
    }

    void init_once() {
        if (initialized) return;
        initialized = true;

        auto add_proc = [&](uint32_t pid, uint32_t ppid, const char* name, const char* disp,
                            const char* pub, const char* path, const char* cmd,
                            ProcessCategory cat, bool elevated, bool eff, double bcpu,
                            double mem_mb, const char* gpu_eng, double gpu_pct, bool has_win) {
            ProcessInfo p{};
            p.pid = pid;
            p.parent_pid = ppid;
            p.session_id = (cat == ProcessCategory::Windows) ? 0 : 1;
            p.create_time_100ns = 133793900000000000ULL + pid * 100000ULL;
            p.name = name;
            p.display_name = disp;
            p.publisher = pub;
            p.image_path = path;
            p.command_line = cmd;
            p.user_name = (cat == ProcessCategory::Windows) ? "SYSTEM" : "DESKTOP\\User";
            p.category = cat;
            p.status = ProcessStatus::Running;
            p.priority = ProcessPriority::Normal;
            p.arch = ProcessArchitecture::X64;
            p.integrity = elevated ? IntegrityLevel::High : IntegrityLevel::Medium;
            p.is_elevated = elevated;
            p.is_efficiency_mode = eff;
            p.dep_enabled = true;
            p.has_visible_window = has_win;
            if (has_win) {
                p.windows.push_back(WindowInfo{0x00100000ULL + pid, disp, true});
            }
            p.cpu_percent = bcpu;
            p.private_working_set_bytes = static_cast<uint64_t>(mem_mb * 1024.0 * 1024.0);
            p.working_set_bytes = static_cast<uint64_t>(mem_mb * 1.25 * 1024.0 * 1024.0);
            p.peak_working_set_bytes = static_cast<uint64_t>(mem_mb * 1.4 * 1024.0 * 1024.0);
            p.commit_bytes = static_cast<uint64_t>(mem_mb * 1.35 * 1024.0 * 1024.0);
            p.virtual_size_bytes = static_cast<uint64_t>(mem_mb * 4.0 * 1024.0 * 1024.0);
            p.gpu_engine = gpu_eng;
            p.gpu_percent = gpu_pct;
            p.thread_count = 14 + (pid % 24);
            p.handle_count = 320 + (pid % 900);
            p.base_priority = 8;
            procs.push_back(std::move(p));
            base_cpu[pid] = bcpu;
            io_prio[pid] = ProcessIoPriority::Normal;
            mem_prio[pid] = 5;
            affinity[pid] = 0xFFFFULL;
        };

        // Apps
        add_proc(10420, 5240, "KTaskManager.exe", "KTaskManager", "Laster-dev", "C:\\Tools\\KTaskManager.exe", "C:\\Tools\\KTaskManager.exe", ProcessCategory::App, true, false, 0.4, 34.2, "GPU 0 - 3D", 0.7, true);
        add_proc(14288, 5240, "Antigravity.exe", "Antigravity", "Google DeepMind", "C:\\Users\\User\\AppData\\Local\\Antigravity\\Antigravity.exe", "\"Antigravity.exe\" --gpu-sandbox", ProcessCategory::App, false, true, 2.4, 780.0, "GPU 0 - 3D", 1.5, true);
        add_proc(14310, 14288, "Antigravity.exe", "Antigravity", "Google DeepMind", "C:\\Users\\User\\AppData\\Local\\Antigravity\\Antigravity.exe", "\"Antigravity.exe\" --type=renderer", ProcessCategory::App, false, true, 0.8, 245.0, "", 0.0, false);
        add_proc(8840, 5240, "Code.exe", "Visual Studio Code", "Microsoft Corporation", "C:\\Users\\User\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe", "\"Code.exe\" D:\\KTaskManager", ProcessCategory::App, false, false, 3.2, 960.0, "GPU 0 - 3D", 1.8, true);
        add_proc(8892, 8840, "Code.exe", "Visual Studio Code", "Microsoft Corporation", "C:\\Users\\User\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe", "\"Code.exe\" --type=extensionHost", ProcessCategory::App, false, false, 0.9, 310.0, "", 0.0, false);
        add_proc(6120, 5240, "chrome.exe", "Google Chrome", "Google LLC", "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", "\"chrome.exe\" --profile-directory=Default", ProcessCategory::App, false, true, 2.1, 820.0, "GPU 0 - Video Decode", 3.4, true);
        add_proc(6184, 6120, "chrome.exe", "Google Chrome", "Google LLC", "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", "\"chrome.exe\" --type=gpu-process", ProcessCategory::App, false, false, 0.7, 290.0, "GPU 0 - 3D", 1.1, false);
        add_proc(9512, 5240, "msedge.exe", "Microsoft Edge", "Microsoft Corporation", "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe", "\"msedge.exe\"", ProcessCategory::App, false, true, 1.1, 512.0, "GPU 0 - 3D", 0.8, true);
        add_proc(18320, 5240, "WeChat.exe", "WeChat", "Tencent", "C:\\Program Files\\Tencent\\WeChat\\WeChat.exe", "\"WeChat.exe\"", ProcessCategory::App, false, false, 0.5, 296.0, "", 0.0, true);
        add_proc(19404, 5240, "local_dev_tool.exe", "local_dev_tool.exe", "", "D:\\Projects\\unsigned_tool.exe", "D:\\Projects\\unsigned_tool.exe --watch", ProcessCategory::App, false, false, 1.4, 142.0, "", 0.0, true);
        add_proc(21096, 5240, "forged_sample.exe", "forged_sample.exe", "", "D:\\Sandbox\\forged_sample.exe", "D:\\Sandbox\\forged_sample.exe --test", ProcessCategory::App, false, false, 0.7, 68.5, "", 0.0, true);
        add_proc(5240, 1120, "explorer.exe", "File Explorer", "Microsoft Corporation", "C:\\Windows\\explorer.exe", "C:\\Windows\\explorer.exe", ProcessCategory::App, false, false, 0.4, 118.0, "GPU 0 - 3D", 0.4, true);

        // Background
        add_proc(15900, 784, "ai_runtime.exe", "Local AI Runtime", "Intel Corporation", "C:\\Program Files\\AI\\ai_runtime.exe", "\"ai_runtime.exe\" --device=npu", ProcessCategory::Background, false, false, 1.5, 420.0, "NPU 0 - Compute", 3.6, false);
        add_proc(4420, 4, "vmmemWSL", "VmmemWSL", "Microsoft Corporation", "C:\\Windows\\System32\\vmmem", "vmmemWSL", ProcessCategory::Background, true, false, 0.9, 1840.0, "", 0.0, false);
        add_proc(2180, 784, "SearchHost.exe", "Search", "Microsoft Corporation", "C:\\Windows\\SystemApps\\SearchHost.exe", "SearchHost.exe", ProcessCategory::Background, false, true, 0.1, 74.0, "", 0.0, false);

        // Windows
        add_proc(1120, 784, "dwm.exe", "Desktop Window Manager", "Microsoft Corporation", "C:\\Windows\\System32\\dwm.exe", "dwm.exe", ProcessCategory::Windows, true, false, 0.6, 164.0, "GPU 0 - 3D", 1.2, false);
        add_proc(784, 4, "svchost.exe", "Service Host: Local System", "Microsoft Corporation", "C:\\Windows\\System32\\svchost.exe", "svchost.exe -k netsvcs", ProcessCategory::Windows, true, false, 0.3, 92.0, "", 0.0, false);
        add_proc(4, 0, "System", "NT Kernel & System", "Microsoft Corporation", "C:\\Windows\\System32\\ntoskrnl.exe", "", ProcessCategory::Windows, true, false, 0.5, 112.0, "", 0.0, false);

        services = {
            {"EventLog", "Windows Event Log", "Windows Event Log", "LocalServiceNetworkRestricted", 784, ServiceState::Running, ServiceStartupType::Automatic, 0},
            {"Dhcp", "DHCP Client", "DHCP Client", "LocalServiceNetworkRestricted", 784, ServiceState::Running, ServiceStartupType::Automatic, 0},
            {"Dnscache", "DNS Client", "DNS Client", "NetworkService", 784, ServiceState::Running, ServiceStartupType::Automatic, 0},
            {"WinDefend", "Microsoft Defender", "Microsoft Defender Antivirus Service", "WinDefend", 3212, ServiceState::Running, ServiceStartupType::Automatic, 0},
            {"WslService", "WSL Service", "Windows Subsystem for Linux Service", "", 4420, ServiceState::Running, ServiceStartupType::Manual, 0},
            {"Spooler", "Print Spooler", "Print Spooler", "", 0, ServiceState::Stopped, ServiceStartupType::Manual, 0},
            {"wuauserv", "Windows Update", "Windows Update", "netsvcs", 0, ServiceState::Stopped, ServiceStartupType::Manual, 0}
        };

        startups = {
            {"hkcu:ktaskmgr", "KTaskManager", "Laster-dev", "C:\\Tools\\KTaskManager.exe", "C:\\Tools\\KTaskManager.exe", "KTaskManager", "HKCU\\Run", "", StartupSource::RegistryCurrentUser, StartupImpact::Low, true, true, true},
            {"hkcu:wechat", "WeChat", "Tencent", "\"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe\"", "C:\\Program Files\\Tencent\\WeChat\\WeChat.exe", "WeChat", "HKCU\\Run", "", StartupSource::RegistryCurrentUser, StartupImpact::Medium, true, true, true},
            {"hkcu:edge", "Microsoft Edge Auto-Launch", "Microsoft Corporation", "\"msedge.exe\" --no-startup-window", "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe", "MicrosoftEdgeAutoLaunch", "HKCU\\Run", "", StartupSource::RegistryCurrentUser, StartupImpact::High, false, true, true}
        };

        app_history = {
            {"Microsoft Store", "Microsoft.WindowsStore_8wekyb3d8bbwe", "Microsoft Corporation", "C:\\Program Files\\WindowsApps\\Store.exe", 42000ULL, 128ULL * 1024 * 1024, 0, 0, true},
            {"Windows Terminal", "Microsoft.WindowsTerminal_8wekyb3d8bbwe", "Microsoft Corporation", "C:\\Program Files\\WindowsApps\\wt.exe", 98000ULL, 42ULL * 1024 * 1024, 0, 0, true},
            {"Snipping Tool", "Microsoft.ScreenSketch_8wekyb3d8bbwe", "Microsoft Corporation", "C:\\Program Files\\WindowsApps\\ScreenSketch.exe", 18000ULL, 12ULL * 1024 * 1024, 0, 0, true}
        };

        conns = {
            {"TCP", "192.168.1.42", 54312, "142.250.190.46", 443, "ESTABLISHED", 6120, "chrome.exe", "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", 0, 0},
            {"TCP", "192.168.1.42", 54388, "34.117.59.81", 443, "ESTABLISHED", 14288, "Antigravity.exe", "C:\\Users\\User\\AppData\\Local\\Antigravity\\Antigravity.exe", 0, 0},
            {"TCP", "127.0.0.1", 5173, "0.0.0.0", 0, "LISTEN", 8840, "Code.exe", "C:\\Users\\User\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe", 0, 0},
            {"TCP", "127.0.0.1", 8080, "0.0.0.0", 0, "LISTEN", 19404, "local_dev_tool.exe", "D:\\Projects\\unsigned_tool.exe", 0, 0},
            {"TCP", "192.168.1.42", 54109, "101.91.42.198", 443, "ESTABLISHED", 18320, "WeChat.exe", "C:\\Program Files\\Tencent\\WeChat\\WeChat.exe", 0, 0},
            {"UDP", "0.0.0.0", 5353, "*", 0, "", 784, "svchost.exe", "C:\\Windows\\System32\\svchost.exe", 0, 0}
        };

        power_plans = {
            {"381b4222-f694-41f0-9685-ff5bb260df2e", "Balanced", true},
            {"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c", "High performance", false},
            {"a1841308-3541-4fab-bc81-f71556f20b4a", "Power saver", false}
        };
        run_mru = {"cmd", "powershell", "wt", "notepad", "regedit"};

        // Initialize Performance Snapshot (CPU, Memory, Disk, Network, GPU, NPU, Battery, Bluetooth)
        perf.cpu.name = "Intel(R) Core(TM) Ultra 9 285K";
        perf.cpu.sockets = 1;
        perf.cpu.physical_cores = 16;
        perf.cpu.logical_processors = 16;
        perf.cpu.p_cores = 8;
        perf.cpu.e_cores = 8;
        perf.cpu.logical_is_p_core = {1,1,1,1,1,1,1,1, 0,0,0,0,0,0,0,0};
        perf.cpu.virtualization_enabled = true;
        perf.cpu.vbs_enabled = true;
        perf.cpu.l1_cache_bytes = 1536ULL * 1024;
        perf.cpu.l2_cache_bytes = 36ULL * 1024 * 1024;
        perf.cpu.l3_cache_bytes = 36ULL * 1024 * 1024;
        perf.cpu.base_speed_ghz = 3.70;
        perf.cpu.current_speed_ghz = 5.42;
        perf.cpu.power_watts = 38.4;
        perf.cpu.per_core_utilization.assign(16, 12.0);
        perf.cpu.per_core_history.resize(16);
        perf.cpu.per_core_kernel_history.resize(16);

        perf.memory.total_physical_bytes = 32ULL * 1024 * 1024 * 1024;
        perf.memory.in_use_bytes = 15800ULL * 1024 * 1024;
        perf.memory.available_bytes = perf.memory.total_physical_bytes - perf.memory.in_use_bytes;
        perf.memory.cached_bytes = 11200ULL * 1024 * 1024;
        perf.memory.standby_bytes = 10400ULL * 1024 * 1024;
        perf.memory.modified_bytes = 420ULL * 1024 * 1024;
        perf.memory.free_bytes = 5600ULL * 1024 * 1024;
        perf.memory.committed_bytes = 19400ULL * 1024 * 1024;
        perf.memory.commit_limit_bytes = 48ULL * 1024 * 1024 * 1024;
        perf.memory.paged_pool_bytes = 920ULL * 1024 * 1024;
        perf.memory.non_paged_pool_bytes = 610ULL * 1024 * 1024;
        perf.memory.speed_mts = 6400;
        perf.memory.slots_used = 2;
        perf.memory.slots_total = 4;
        perf.memory.form_factor = "DIMM";
        perf.memory.memory_type = "DDR5";

        DiskPerformance d0{};
        d0.index = 0;
        d0.name = "Disk 0 (C: D:)";
        d0.model = "Samsung SSD 990 PRO 2TB";
        d0.drive_letters = "C: D:";
        d0.media_type = DiskMediaType::NVMe;
        d0.bus_type = 17; // NVMe
        d0.capacity_bytes = 2000ULL * 1000 * 1000 * 1000;
        d0.formatted_bytes = 1998ULL * 1000 * 1000 * 1000;
        d0.is_system_disk = true;
        d0.has_page_file = true;
        d0.temperature_c = 41.0;
        d0.avg_response_time_ms = 0.4;
        perf.disks.push_back(std::move(d0));

        NetworkAdapterPerformance n0{};
        n0.luid = 1;
        n0.name = "Wi-Fi";
        n0.description = "Intel(R) Wi-Fi 7 BE200 320MHz";
        n0.connection_type = "Wi-Fi";
        n0.ssid = "Office-WiFi7-6G";
        n0.ipv4_address = "192.168.1.42";
        n0.ipv6_address = "fe80::21b:44ff:fe11:3ab7";
        n0.link_speed_bps = 2400000000ULL;
        n0.signal_strength = 95;
        n0.connected = true;
        perf.networks.push_back(std::move(n0));

        GpuPerformance g0{};
        g0.index = 0;
        g0.luid = 100;
        g0.name = "NVIDIA GeForce RTX 4080 SUPER";
        g0.driver_version = "566.36";
        g0.driver_date = "2026-11-18";
        g0.directx_version = "12 (FL 12.2)";
        g0.physical_location = "PCI bus 1, device 0, function 0";
        g0.dedicated_total_bytes = 16ULL * 1024 * 1024 * 1024;
        g0.dedicated_used_bytes = 3200ULL * 1024 * 1024;
        g0.shared_total_bytes = 16ULL * 1024 * 1024 * 1024;
        g0.shared_used_bytes = 420ULL * 1024 * 1024;
        g0.temperature_c = 45.0;
        g0.power_watts = 42.5;
        g0.power_limit_watts = 320.0;
        g0.core_clock_mhz = 2550;
        g0.mem_clock_mhz = 11500;
        g0.engines = {
            {"3D", 9.0, {}},
            {"Copy", 1.2, {}},
            {"Video Decode", 4.0, {}},
            {"Video Encode", 0.0, {}}
        };
        perf.gpus.push_back(std::move(g0));

        GpuPerformance npu{};
        npu.index = 0;
        npu.luid = 200;
        npu.is_npu = true;
        npu.name = "Intel(R) AI Boost (NPU)";
        npu.driver_version = "32.0.100.3104";
        npu.driver_date = "2026-10-12";
        npu.directx_version = "MCDM 1.2";
        npu.shared_total_bytes = 16ULL * 1024 * 1024 * 1024;
        npu.shared_used_bytes = 420ULL * 1024 * 1024;
        npu.engines = {{"Compute", 3.5, {}}};
        perf.npus.push_back(std::move(npu));

        perf.battery.present = true;
        perf.battery.ac_online = true;
        perf.battery.is_charging = true;
        perf.battery.charge_percent = 86;
        perf.battery.design_capacity_mwh = 90000;
        perf.battery.full_charged_capacity_mwh = 87400;
        perf.battery.remaining_capacity_mwh = 75164;
        perf.battery.power_watts = 18.5;
        perf.battery.voltage_v = 16.24;
        perf.battery.cycle_count = 42;
        perf.battery.health_percent = 97.1;

        perf.bluetooth.present = true;
        perf.bluetooth.radio_on = true;
        perf.bluetooth.radio_name = "Intel(R) Wireless Bluetooth(R)";
        perf.bluetooth.connected_count = 2;
        perf.bluetooth.paired_count = 2;
        perf.bluetooth.devices = {
            {"MX Master 3S", "D4:5D:64:1A:2B:3C", "Mouse", true, true, true, 84},
            {"AirPods Pro 2", "A8:91:3D:77:9E:10", "Audio", true, true, true, 92}
        };

        // Pre-populate 60 samples of smooth realistic waves
        for (int i = 0; i < 60; ++i) {
            tick_internal();
        }
    }

    void tick_internal() {
        ++seq;
        ++uptime_sec;
        double sum_cpu = 0.0, sum_mem = 0.0, sum_disk = 0.0, sum_net = 0.0, sum_gpu = 0.0, sum_npu = 0.0;
        for (auto& p : procs) {
            if (p.status == ProcessStatus::Suspended) {
                p.cpu_percent = 0.0;
                p.disk_total_bytes_per_sec = 0.0;
                p.disk_io_bytes_per_sec = 0.0;
                p.network_bytes_per_sec = 0.0;
                p.gpu_percent = 0.0;
                p.power_usage = PowerUsageLevel::VeryLow;
                p.power_usage_trend = PowerUsageTrend::Stable;
            } else {
                const double bc = base_cpu[p.pid];
                const double jitter = (rand01() - 0.48) * 1.4;
                const double spike = (rand01() > 0.94) ? rand01() * 4.0 : 0.0;
                const double prev_cpu = p.cpu_percent;
                p.cpu_percent = std::clamp(bc + jitter + spike, 0.0, 45.0);
                const double dm = (rand01() - 0.5) * 2.5 * 1024.0 * 1024.0;
                p.private_working_set_bytes = static_cast<uint64_t>(
                    std::max<double>(16.0 * 1024.0 * 1024.0, static_cast<double>(p.private_working_set_bytes) + dm));
                p.working_set_bytes = static_cast<uint64_t>(static_cast<double>(p.private_working_set_bytes) * 1.22);
                const double d_bps = (rand01() > 0.72) ? rand01() * 4.5 * 1024.0 * 1024.0 : 0.0;
                p.disk_read_bytes_per_sec = d_bps * 0.65;
                p.disk_write_bytes_per_sec = d_bps * 0.35;
                p.disk_total_bytes_per_sec = d_bps;
                p.disk_io_bytes_per_sec = d_bps;
                const double n_bps = (rand01() > 0.68) ? rand01() * 2.4 * 1024.0 * 1024.0 : 0.0;
                p.network_recv_bytes_per_sec = n_bps * 0.8;
                p.network_send_bytes_per_sec = n_bps * 0.2;
                p.network_bytes_per_sec = n_bps;
                if (!p.gpu_engine.empty()) {
                    p.gpu_percent = std::clamp(p.gpu_percent * 0.65 + rand01() * 4.2, 0.0, 38.0);
                }
                const double score = p.cpu_percent * 2.0 + p.gpu_percent * 1.8;
                if (score > 14.0) p.power_usage = PowerUsageLevel::High;
                else if (score > 6.0) p.power_usage = PowerUsageLevel::Moderate;
                else if (score > 2.0) p.power_usage = PowerUsageLevel::Low;
                else p.power_usage = PowerUsageLevel::VeryLow;
                p.power_usage_trend = (p.cpu_percent > prev_cpu + 0.5)
                    ? PowerUsageTrend::Rising
                    : ((p.cpu_percent + 0.5 < prev_cpu) ? PowerUsageTrend::Falling : PowerUsageTrend::Stable);
            }
            sum_cpu += p.cpu_percent;
            sum_mem += static_cast<double>(p.private_working_set_bytes);
            sum_disk += p.disk_total_bytes_per_sec;
            sum_net += p.network_bytes_per_sec;
            if (p.gpu_engine.rfind("NPU", 0) == 0) sum_npu += p.gpu_percent;
            else sum_gpu += p.gpu_percent;
        }

        perf.cpu.total_utilization = std::clamp(sum_cpu, 2.0, 98.0);
        perf.cpu.kernel_utilization = perf.cpu.total_utilization * 0.24;
        perf.cpu.current_speed_ghz = std::clamp(4.85 + perf.cpu.total_utilization * 0.02, 3.70, 5.70);
        perf.cpu.power_watts = 28.0 + perf.cpu.total_utilization * 0.9;
        perf.cpu.process_count = static_cast<uint32_t>(procs.size());
        perf.cpu.thread_count = 2410 + static_cast<uint32_t>(seq % 40);
        perf.cpu.handle_count = 94200 + static_cast<uint32_t>((seq * 17) % 800);
        perf.cpu.uptime_seconds = uptime_sec;
        perf.cpu.total_history.push(static_cast<float>(perf.cpu.total_utilization));
        perf.cpu.kernel_history.push(static_cast<float>(perf.cpu.kernel_utilization));
        for (size_t c = 0; c < perf.cpu.per_core_utilization.size(); ++c) {
            double cv = std::clamp(perf.cpu.total_utilization * (0.5 + rand01()), 0.5, 99.0);
            perf.cpu.per_core_utilization[c] = cv;
            perf.cpu.per_core_history[c].push(static_cast<float>(cv));
            perf.cpu.per_core_kernel_history[c].push(static_cast<float>(cv * 0.24));
        }

        perf.memory.in_use_bytes = static_cast<uint64_t>(std::clamp(
            8.0 * 1024.0 * 1024.0 * 1024.0 + sum_mem,
            6.0 * 1024.0 * 1024.0 * 1024.0,
            30.5 * 1024.0 * 1024.0 * 1024.0));
        perf.memory.available_bytes = perf.memory.total_physical_bytes - perf.memory.in_use_bytes;
        perf.memory.utilization_percent =
            100.0 * static_cast<double>(perf.memory.in_use_bytes) / static_cast<double>(perf.memory.total_physical_bytes);
        perf.memory.history.push(static_cast<float>(perf.memory.utilization_percent));

        if (!perf.disks.empty()) {
            auto& d = perf.disks[0];
            d.read_bytes_per_sec = sum_disk * 0.65;
            d.write_bytes_per_sec = sum_disk * 0.35;
            d.active_time_percent = std::clamp(sum_disk / (1024.0 * 1024.0) * 1.8, 0.0, 100.0);
            d.avg_response_time_ms = 0.3 + d.active_time_percent * 0.04;
            d.active_history.push(static_cast<float>(d.active_time_percent));
            d.throughput_history.push(static_cast<float>(sum_disk / 1024.0));
            d.read_kbps_history.push(static_cast<float>(d.read_bytes_per_sec / 1024.0));
            d.write_kbps_history.push(static_cast<float>(d.write_bytes_per_sec / 1024.0));
        }
        if (!perf.networks.empty()) {
            auto& n = perf.networks[0];
            n.recv_bps = sum_net * 0.8 * 8.0;
            n.send_bps = sum_net * 0.2 * 8.0;
            n.recv_kbps_history.push(static_cast<float>(n.recv_bps / 1000.0));
            n.send_kbps_history.push(static_cast<float>(n.send_bps / 1000.0));
        }
        if (!perf.gpus.empty()) {
            auto& g = perf.gpus[0];
            g.overall_utilization = std::clamp(sum_gpu, 0.5, 100.0);
            g.temperature_c = 43.0 + g.overall_utilization * 0.18;
            g.overall_history.push(static_cast<float>(g.overall_utilization));
            g.dedicated_mem_history.push(static_cast<float>(100.0 * g.dedicated_used_bytes / g.dedicated_total_bytes));
            g.shared_mem_history.push(static_cast<float>(100.0 * g.shared_used_bytes / g.shared_total_bytes));
            for (auto& eng : g.engines) {
                double ev = (eng.name == "3D") ? g.overall_utilization : std::clamp(rand01() * 6.0, 0.0, 100.0);
                eng.utilization_percent = ev;
                eng.history.push(static_cast<float>(ev));
            }
        }
        if (!perf.npus.empty()) {
            auto& npu = perf.npus[0];
            npu.overall_utilization = std::clamp(sum_npu, 0.0, 100.0);
            npu.overall_history.push(static_cast<float>(npu.overall_utilization));
            if (!npu.engines.empty()) {
                npu.engines[0].utilization_percent = npu.overall_utilization;
                npu.engines[0].history.push(static_cast<float>(npu.overall_utilization));
            }
        }
        perf.battery.charge_history.push(static_cast<float>(perf.battery.charge_percent));
        perf.bluetooth.connected_history.push(static_cast<float>(perf.bluetooth.connected_count));
    }

    std::vector<ProcessGroup> build_groups() const {
        std::vector<ProcessGroup> groups;
        std::unordered_map<std::string, size_t> key_idx;
        for (const auto& p : procs) {
            std::string key = std::to_string(static_cast<int>(p.category)) + ":" + p.name;
            auto it = key_idx.find(key);
            if (it == key_idx.end()) {
                ProcessGroup g{};
                g.group_key = key;
                g.name = p.display_name.empty() ? p.name : p.display_name;
                g.primary_image_path = p.image_path;
                g.category = p.category;
                g.primary_pid = p.pid;
                g.cpu_percent = p.cpu_percent;
                g.memory_bytes = p.private_working_set_bytes;
                g.disk_bytes_per_sec = p.disk_total_bytes_per_sec;
                g.network_bytes_per_sec = p.network_bytes_per_sec;
                g.gpu_percent = p.gpu_percent;
                g.gpu_engine = p.gpu_engine;
                g.power_usage = p.power_usage;
                g.power_usage_trend = p.power_usage_trend;
                g.any_suspended = (p.status == ProcessStatus::Suspended);
                g.any_efficiency_mode = p.is_efficiency_mode;
                g.all_efficiency_mode = p.is_efficiency_mode;
                g.child_pids.push_back(p.pid);
                key_idx[key] = groups.size();
                groups.push_back(std::move(g));
            } else {
                auto& g = groups[it->second];
                g.cpu_percent += p.cpu_percent;
                g.memory_bytes += p.private_working_set_bytes;
                g.disk_bytes_per_sec += p.disk_total_bytes_per_sec;
                g.network_bytes_per_sec += p.network_bytes_per_sec;
                g.gpu_percent += p.gpu_percent;
                if (g.gpu_engine.empty() && !p.gpu_engine.empty()) g.gpu_engine = p.gpu_engine;
                g.any_suspended = g.any_suspended || (p.status == ProcessStatus::Suspended);
                g.any_efficiency_mode = g.any_efficiency_mode || p.is_efficiency_mode;
                g.all_efficiency_mode = g.all_efficiency_mode && p.is_efficiency_mode;
                g.child_pids.push_back(p.pid);
            }
        }
        return groups;
    }

    SnapshotPtr make_snapshot() {
        auto snap = std::make_shared<SystemSnapshot>();
        snap->sequence_id = seq;
        snap->timestamp_ms = win::now_monotonic_ms();
        snap->sample_interval_sec = 1.0;
        snap->is_elevated = true;
        snap->last_bios_time_ms = 6400;
        snap->app_history_since_date = "2026/12/01";
        snap->processes = procs;
        snap->process_groups = build_groups();
        snap->performance = perf;
        snap->app_history = app_history;
        snap->startup_apps = startups;
        snap->services = services;
        snap->connections = conns;

        UserSessionInfo u{};
        u.session_id = 1;
        u.user_name = "User";
        u.domain = "DESKTOP";
        u.session_name = "Console";
        u.state = UserSessionState::Active;
        for (const auto& p : procs) {
            if (p.session_id == 1) {
                u.process_pids.push_back(p.pid);
                u.cpu_percent += p.cpu_percent;
                u.memory_bytes += p.private_working_set_bytes;
                u.disk_bytes_per_sec += p.disk_io_bytes_per_sec;
                u.network_bytes_per_sec += p.network_bytes_per_sec;
            }
        }
        snap->users.push_back(std::move(u));
        return snap;
    }
};

MockWorld& world() {
    static MockWorld w;
    w.init_once();
    return w;
}

// Crisp 2x-supersampled procedural RGBA icons (cached once at startup, zero per-frame allocations)
struct Canvas2x {
    static constexpr int kSz = 16;
    static constexpr int kHi = 32;
    std::array<uint8_t, kHi * kHi * 4> buf{};

    void blend_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || x >= kHi || y < 0 || y >= kHi || a == 0) return;
        const size_t i = static_cast<size_t>((y * kHi + x) * 4);
        const float sa = a / 255.0f;
        const float da = buf[i + 3] / 255.0f;
        const float oa = sa + da * (1.0f - sa);
        if (oa <= 1e-5f) return;
        buf[i + 0] = static_cast<uint8_t>(std::clamp((r * sa + buf[i + 0] * da * (1.0f - sa)) / oa, 0.0f, 255.0f));
        buf[i + 1] = static_cast<uint8_t>(std::clamp((g * sa + buf[i + 1] * da * (1.0f - sa)) / oa, 0.0f, 255.0f));
        buf[i + 2] = static_cast<uint8_t>(std::clamp((b * sa + buf[i + 2] * da * (1.0f - sa)) / oa, 0.0f, 255.0f));
        buf[i + 3] = static_cast<uint8_t>(std::clamp(oa * 255.0f, 0.0f, 255.0f));
    }

    void fill_rrect(float x0, float y0, float x1, float y1, float rad, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        for (int y = 0; y < kHi; ++y) {
            for (int x = 0; x < kHi; ++x) {
                float px = x + 0.5f, py = y + 0.5f;
                float cx = std::clamp(px, x0 + rad, x1 - rad);
                float cy = std::clamp(py, y0 + rad, y1 - rad);
                float d = std::hypot(px - cx, py - cy);
                if (d <= rad) blend_px(x, y, r, g, b, a);
            }
        }
    }

    void fill_circle(float cx, float cy, float rad, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        for (int y = 0; y < kHi; ++y) {
            for (int x = 0; x < kHi; ++x) {
                float d = std::hypot((x + 0.5f) - cx, (y + 0.5f) - cy);
                if (d <= rad) blend_px(x, y, r, g, b, a);
            }
        }
    }

    void draw_seg(float x0, float y0, float x1, float y1, float thick, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        const float dx = x1 - x0, dy = y1 - y0;
        const float len2 = dx * dx + dy * dy;
        const float hr = thick * 0.5f;
        for (int y = 0; y < kHi; ++y) {
            for (int x = 0; x < kHi; ++x) {
                float px = x + 0.5f, py = y + 0.5f;
                float t = (len2 > 1e-4f) ? std::clamp(((px - x0) * dx + (py - y0) * dy) / len2, 0.0f, 1.0f) : 0.0f;
                float d = std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
                if (d <= hr) blend_px(x, y, r, g, b, a);
            }
        }
    }

    RgbaImagePtr finish() const {
        auto img = std::make_shared<RgbaImage>();
        img->width = kSz;
        img->height = kSz;
        img->pixels.resize(kSz * kSz * 4, 0);
        for (int y = 0; y < kSz; ++y) {
            for (int x = 0; x < kSz; ++x) {
                uint32_t sr = 0, sg = 0, sb = 0, sa = 0;
                for (int dy = 0; dy < 2; ++dy) {
                    for (int dx = 0; dx < 2; ++dx) {
                        size_t si = static_cast<size_t>(((y * 2 + dy) * kHi + (x * 2 + dx)) * 4);
                        uint32_t a = buf[si + 3];
                        sr += buf[si + 0] * a;
                        sg += buf[si + 1] * a;
                        sb += buf[si + 2] * a;
                        sa += a;
                    }
                }
                size_t di = static_cast<size_t>((y * kSz + x) * 4);
                uint32_t out_a = sa / 4;
                img->pixels[di + 3] = static_cast<uint8_t>(out_a);
                if (sa > 0) {
                    img->pixels[di + 0] = static_cast<uint8_t>(sr / sa);
                    img->pixels[di + 1] = static_cast<uint8_t>(sg / sa);
                    img->pixels[di + 2] = static_cast<uint8_t>(sb / sa);
                }
            }
        }
        return img;
    }
};

RgbaImagePtr make_icon_ktaskmgr() {
    Canvas2x c;
    c.fill_rrect(2, 3, 30, 29, 6, 18, 46, 82);
    c.fill_rrect(4, 5, 28, 27, 4, 24, 68, 122);
    c.draw_seg(6, 19, 11, 19, 2.6f, 96, 218, 255);
    c.draw_seg(11, 19, 14, 10, 2.6f, 96, 218, 255);
    c.draw_seg(14, 10, 18, 22, 2.6f, 96, 218, 255);
    c.draw_seg(18, 22, 21, 15, 2.6f, 96, 218, 255);
    c.draw_seg(21, 15, 26, 15, 2.6f, 96, 218, 255);
    return c.finish();
}

RgbaImagePtr make_icon_chrome() {
    Canvas2x c;
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 32; ++x) {
            float dx = (x + 0.5f) - 16.0f, dy = (y + 0.5f) - 16.0f;
            float d = std::hypot(dx, dy);
            if (d <= 13.5f && d >= 6.2f) {
                float ang = std::atan2(dy, dx);
                if (ang > -2.6f && ang < -0.5f) c.blend_px(x, y, 234, 67, 53, 255);       // Red
                else if (ang >= -0.5f && ang < 1.6f) c.blend_px(x, y, 251, 188, 5, 255); // Yellow
                else c.blend_px(x, y, 52, 168, 83, 255);                                  // Green
            }
        }
    }
    c.fill_circle(16, 16, 6.2f, 255, 255, 255);
    c.fill_circle(16, 16, 4.6f, 66, 133, 244);
    return c.finish();
}

RgbaImagePtr make_icon_edge() {
    Canvas2x c;
    c.fill_circle(16, 16, 13.5f, 12, 118, 206);
    c.fill_circle(19, 12, 9.5f, 40, 206, 182);
    c.fill_circle(15, 19, 6.2f, 16, 86, 178);
    c.fill_circle(17, 17, 4.2f, 24, 24, 30, 210);
    return c.finish();
}

RgbaImagePtr make_icon_vscode() {
    Canvas2x c;
    c.fill_rrect(2, 2, 30, 30, 6, 18, 30, 48);
    c.draw_seg(8, 10, 23, 24, 4.0f, 0, 122, 204);
    c.draw_seg(8, 22, 23, 8, 4.0f, 36, 168, 245);
    c.draw_seg(23, 7, 23, 25, 4.5f, 0, 152, 236);
    return c.finish();
}

RgbaImagePtr make_icon_explorer() {
    Canvas2x c;
    c.fill_rrect(3, 6, 15, 13, 2.5f, 218, 162, 36);
    c.fill_rrect(3, 9, 29, 26, 3.0f, 246, 196, 62);
    c.fill_rrect(3, 13, 29, 26, 3.0f, 252, 214, 92);
    c.fill_rrect(10, 21, 22, 26, 1.5f, 42, 138, 228);
    return c.finish();
}

RgbaImagePtr make_icon_wechat() {
    Canvas2x c;
    c.fill_rrect(2, 2, 30, 30, 7, 7, 193, 96);
    c.fill_circle(13, 14, 6.5f, 255, 255, 255);
    c.fill_circle(20, 19, 5.2f, 230, 252, 238);
    c.fill_circle(11, 13, 1.2f, 7, 193, 96);
    c.fill_circle(15, 13, 1.2f, 7, 193, 96);
    return c.finish();
}

RgbaImagePtr make_icon_antigravity() {
    Canvas2x c;
    c.fill_rrect(2, 2, 30, 30, 7, 46, 36, 94);
    c.draw_seg(9, 24, 16, 7, 3.6f, 128, 178, 255);
    c.draw_seg(16, 7, 23, 24, 3.6f, 192, 132, 252);
    c.draw_seg(11.5f, 18.5f, 20.5f, 18.5f, 2.6f, 165, 165, 255);
    return c.finish();
}

RgbaImagePtr make_icon_window_generic(uint8_t bar_r, uint8_t bar_g, uint8_t bar_b) {
    Canvas2x c;
    c.fill_rrect(3, 4, 29, 28, 3.5f, 215, 222, 235);
    c.fill_rrect(5, 10, 27, 26, 2.0f, 44, 48, 60);
    c.fill_rrect(3, 4, 29, 10, 3.0f, bar_r, bar_g, bar_b);
    return c.finish();
}

RgbaImagePtr make_icon_uac_shield() {
    Canvas2x c;
    for (int y = 3; y <= 28; ++y) {
        float hw = (y <= 16) ? 10.5f : std::max(1.0f, 10.5f * (29.0f - y) / 13.0f);
        for (int x = 0; x < 32; ++x) {
            float dx = std::abs((x + 0.5f) - 16.0f);
            if (dx <= hw) {
                bool left = (x < 16), top = (y < 16);
                if (dx >= hw - 1.6f || y <= 4) c.blend_px(x, y, 220, 230, 245, 255);
                else if ((left && top) || (!left && !top)) c.blend_px(x, y, 248, 202, 48, 255);
                else c.blend_px(x, y, 36, 138, 238, 255);
            }
        }
    }
    return c.finish();
}

} // namespace

// ==================== AppConfig (in-memory for WASM) ====================
std::string AppConfig::default_path() { return "settings.ini"; }
AppConfig AppConfig::load(const std::string&) {
    AppConfig cfg{};
    cfg.is_dark = true;
    cfg.theme_mode = 2;
    cfg.backdrop_idx = 0; // Default dark Mica backdrop matching desktop
    cfg.hardware_acceleration = false;
    cfg.pointer_reveal_enabled = true;
    cfg.animation_mode = 1; // Keep animations enabled by default in WASM
    cfg.highlight_unsigned_processes = true;
    return cfg;
}
bool AppConfig::save(const AppConfig&, const std::string&) { return true; }

// ==================== IconCache ====================
struct IconCache::Impl {
    RgbaImagePtr app_icon       = make_icon_window_generic(74, 144, 226);
    RgbaImagePtr svc_icon       = make_icon_window_generic(120, 130, 150);
    RgbaImagePtr uac_icon       = make_icon_uac_shield();
    RgbaImagePtr ktaskmgr_icon  = make_icon_ktaskmgr();
    RgbaImagePtr chrome_icon    = make_icon_chrome();
    RgbaImagePtr edge_icon      = make_icon_edge();
    RgbaImagePtr vscode_icon    = make_icon_vscode();
    RgbaImagePtr explorer_icon  = make_icon_explorer();
    RgbaImagePtr wechat_icon    = make_icon_wechat();
    RgbaImagePtr antigrav_icon  = make_icon_antigravity();
    RgbaImagePtr unsigned_icon  = make_icon_window_generic(220, 168, 42);
    RgbaImagePtr forged_icon    = make_icon_window_generic(220, 68, 68);
};
IconCache::IconCache() : impl_(std::make_unique<Impl>()) {}
IconCache::~IconCache() = default;
RgbaImagePtr IconCache::get_icon_for_path(const std::string& p, bool) {
    if (p.find("KTaskManager") != std::string::npos || p.find("Taskmgr") != std::string::npos) return impl_->ktaskmgr_icon;
    if (p.find("chrome") != std::string::npos) return impl_->chrome_icon;
    if (p.find("msedge") != std::string::npos) return impl_->edge_icon;
    if (p.find("Code") != std::string::npos) return impl_->vscode_icon;
    if (p.find("explorer") != std::string::npos) return impl_->explorer_icon;
    if (p.find("WeChat") != std::string::npos) return impl_->wechat_icon;
    if (p.find("Antigravity") != std::string::npos) return impl_->antigrav_icon;
    if (p.find("unsigned") != std::string::npos) return impl_->unsigned_icon;
    if (p.find("forged") != std::string::npos) return impl_->forged_icon;
    if (p.find("svchost") != std::string::npos || p.find("filemgmt") != std::string::npos) return impl_->svc_icon;
    return impl_->app_icon;
}
RgbaImagePtr IconCache::get_icon_for_path_sized(const std::string& p, int) { return get_icon_for_path(p, true); }
RgbaImagePtr IconCache::try_get_icon_for_path(const std::string& p, bool l) { return get_icon_for_path(p, l); }
void IconCache::set_async_ready_callback(std::function<void()>) {}
RgbaImagePtr IconCache::get_icon_for_window(uint64_t, const std::string& p) { return get_icon_for_path(p, false); }
RgbaImagePtr IconCache::get_icon_for_package(const std::string&, const std::string& p, const std::string&) { return get_icon_for_path(p, false); }
RgbaImagePtr IconCache::get_icon_for_work_unit(uint32_t, const std::string& p, bool) { return get_icon_for_path(p, false); }
RgbaImagePtr IconCache::get_user_picture(const std::string&, int) { return impl_->app_icon; }
RgbaImagePtr IconCache::default_app_icon(bool) { return impl_->app_icon; }
RgbaImagePtr IconCache::service_host_icon(bool) { return impl_->svc_icon; }
RgbaImagePtr IconCache::service_icon(bool) { return impl_->svc_icon; }
RgbaImagePtr IconCache::uac_shield_icon(bool) { return impl_->uac_icon; }
void IconCache::clear() {}
std::size_t IconCache::cached_count() const { return 8; }

// ==================== BinarySignatureCache ====================
BinarySignatureCache::BinarySignatureCache() = default;
BinarySignatureCache::~BinarySignatureCache() = default;
void BinarySignatureCache::worker_loop() {}
SignatureStatus BinarySignatureCache::inspect_file_sync(const std::string& path) {
    if (path.find("unsigned") != std::string::npos) return SignatureStatus::Unsigned;
    if (path.find("forged") != std::string::npos) return SignatureStatus::Invalid;
    return path.empty() ? SignatureStatus::Unknown : SignatureStatus::Signed;
}
SignatureStatus BinarySignatureCache::query_async(const std::string& path) {
    return inspect_file_sync(path);
}

// ==================== TaskManagerEngine ====================
struct TaskManagerEngine::Impl {
    IconCache icons;
    BinarySignatureCache sigs;
    UpdateSpeed speed = UpdateSpeed::Normal;
    SampleMask mask = SampleMask::All;
    bool running = false;
    SnapshotPtr latest;
    uint64_t next_tok = 1;
    std::unordered_map<uint64_t, SnapshotCallback> subs;
};

TaskManagerEngine::TaskManagerEngine() : impl_(std::make_unique<Impl>()) {
    impl_->latest = world().make_snapshot();
}
TaskManagerEngine::~TaskManagerEngine() = default;

SnapshotPtr TaskManagerEngine::sample_once(SampleMask) {
    world().tick_internal();
    impl_->latest = world().make_snapshot();
    return impl_->latest;
}
void TaskManagerEngine::start(UpdateSpeed sp) { impl_->speed = sp; impl_->running = true; }
void TaskManagerEngine::stop() { impl_->running = false; }
bool TaskManagerEngine::is_running() const noexcept { return impl_->running; }
void TaskManagerEngine::set_update_speed(UpdateSpeed sp) { impl_->speed = sp; }
UpdateSpeed TaskManagerEngine::update_speed() const noexcept { return impl_->speed; }
void TaskManagerEngine::set_active_mask(SampleMask m) noexcept { impl_->mask = m; }
SampleMask TaskManagerEngine::active_mask() const noexcept { return impl_->mask; }
SnapshotPtr TaskManagerEngine::latest_snapshot() const { return impl_->latest; }
IconCache& TaskManagerEngine::icon_cache() noexcept { return impl_->icons; }
BinarySignatureCache& TaskManagerEngine::signature_cache() noexcept { return impl_->sigs; }
bool TaskManagerEngine::is_network_etw_active() const noexcept { return true; }
uint64_t TaskManagerEngine::subscribe(SnapshotCallback cb) {
    uint64_t tok = impl_->next_tok++;
    impl_->subs[tok] = std::move(cb);
    return tok;
}
void TaskManagerEngine::unsubscribe(uint64_t tok) { impl_->subs.erase(tok); }
void TaskManagerEngine::reset_app_history() {
    for (auto& e : world().app_history) { e.cpu_time_ms = 0; e.network_bytes = 0; }
    world().app_history_reset_ft = win::now_filetime_100ns();
}
void TaskManagerEngine::set_app_history_reset_time_ft(uint64_t ft) { world().app_history_reset_ft = ft; }
uint64_t TaskManagerEngine::app_history_reset_time_ft() const noexcept { return world().app_history_reset_ft; }
void TaskManagerEngine::invalidate_startup_cache() {}
void TaskManagerEngine::set_affinity_rules(std::unordered_map<std::string, uint64_t>) {}

// ==================== Controllers (Interactive Simulation) ====================
Status ProcessController::terminate_process(uint32_t pid) {
    auto& ps = world().procs;
    ps.erase(std::remove_if(ps.begin(), ps.end(), [pid](const ProcessInfo& p) { return p.pid == pid; }), ps.end());
    return Status::success();
}
Status ProcessController::terminate_process_tree(uint32_t pid) {
    auto& ps = world().procs;
    ps.erase(std::remove_if(ps.begin(), ps.end(), [pid](const ProcessInfo& p) { return p.pid == pid || p.parent_pid == pid; }), ps.end());
    return Status::success();
}
Status ProcessController::suspend_process(uint32_t pid) {
    for (auto& p : world().procs) if (p.pid == pid) p.status = ProcessStatus::Suspended;
    return Status::success();
}
Status ProcessController::resume_process(uint32_t pid) {
    for (auto& p : world().procs) if (p.pid == pid) p.status = ProcessStatus::Running;
    return Status::success();
}
Result<uint32_t> ProcessController::restart_process(uint32_t pid) { return {Status::success(), pid}; }
Status ProcessController::set_priority(uint32_t pid, ProcessPriority pr) {
    for (auto& p : world().procs) if (p.pid == pid) p.priority = pr;
    return Status::success();
}
Result<ProcessPriority> ProcessController::get_priority(uint32_t pid) {
    for (const auto& p : world().procs) if (p.pid == pid) return {Status::success(), p.priority};
    return {Status::success(), ProcessPriority::Normal};
}
Status ProcessController::set_io_priority(uint32_t pid, ProcessIoPriority pr) {
    world().io_prio[pid] = pr;
    return Status::success();
}
Result<ProcessIoPriority> ProcessController::get_io_priority(uint32_t pid) {
    auto it = world().io_prio.find(pid);
    return {Status::success(), it != world().io_prio.end() ? it->second : ProcessIoPriority::Normal};
}
Status ProcessController::set_memory_priority(uint32_t pid, uint32_t pr) {
    world().mem_prio[pid] = pr;
    return Status::success();
}
Result<uint32_t> ProcessController::get_memory_priority(uint32_t pid) {
    auto it = world().mem_prio.find(pid);
    return {Status::success(), it != world().mem_prio.end() ? it->second : 5u};
}
Status ProcessController::set_affinity(uint32_t pid, uint64_t mask) {
    world().affinity[pid] = mask;
    return Status::success();
}
Result<AffinityInfo> ProcessController::get_affinity(uint32_t pid) {
    auto it = world().affinity.find(pid);
    return {Status::success(), AffinityInfo{it != world().affinity.end() ? it->second : 0xFFFFULL, 0xFFFFULL}};
}
Status ProcessController::set_efficiency_mode(uint32_t pid, bool enable) {
    for (auto& p : world().procs) if (p.pid == pid) p.is_efficiency_mode = enable;
    return Status::success();
}
Result<bool> ProcessController::get_efficiency_mode(uint32_t pid) {
    for (const auto& p : world().procs) if (p.pid == pid) return {Status::success(), p.is_efficiency_mode};
    return {Status::success(), false};
}
Status ProcessController::set_uac_virtualization(uint32_t pid, bool enable) {
    for (auto& p : world().procs) if (p.pid == pid) p.is_uac_virtualized = enable;
    return Status::success();
}
Status ProcessController::create_memory_dump(uint32_t, const std::string&, bool) {
    return Status::error(ErrorCode::NotSupported, 0, "Available in native Windows app");
}
Result<std::vector<ThreadWaitChain>> ProcessController::analyze_wait_chain(uint32_t) {
    return {Status::success(), {}};
}
Status ProcessController::switch_to_window(uint64_t) { return Status::success(); }
Status ProcessController::bring_to_front(uint64_t) { return Status::success(); }
Status ProcessController::maximize_window(uint64_t) { return Status::success(); }
Status ProcessController::minimize_window(uint64_t) { return Status::success(); }
Status ProcessController::close_window(uint64_t) { return Status::success(); }
Status ProcessController::open_file_location(const std::string&) { return Status::success(); }
Status ProcessController::show_file_properties(const std::string&) { return Status::success(); }

Status ServiceController::start_service(const std::string& name, uint32_t) {
    for (auto& s : world().services) if (s.name == name) { s.state = ServiceState::Running; if (s.pid == 0) s.pid = 784; }
    return Status::success();
}
Status ServiceController::stop_service(const std::string& name, uint32_t) {
    for (auto& s : world().services) if (s.name == name) { s.state = ServiceState::Stopped; s.pid = 0; }
    return Status::success();
}
Status ServiceController::restart_service(const std::string& name, uint32_t) { return start_service(name, 0); }
Status ServiceController::set_startup_type(const std::string& name, ServiceStartupType type) {
    for (auto& s : world().services) if (s.name == name) s.startup_type = type;
    return Status::success();
}

Status StartupController::set_startup_enabled(const StartupAppInfo& item, bool enable) {
    for (auto& s : world().startups) if (s.id == item.id) s.enabled = enable;
    return Status::success();
}
Status StartupController::delete_startup_entry(const StartupAppInfo& item) {
    auto& st = world().startups;
    st.erase(std::remove_if(st.begin(), st.end(), [&](const StartupAppInfo& s) { return s.name == item.name; }), st.end());
    return Status::success();
}

Status UserController::disconnect_session(uint32_t) { return Status::success(); }
Status UserController::logoff_session(uint32_t) { return Status::success(); }

void ConnectionCollector::collect(const std::vector<ProcessInfo>&, std::vector<NetworkConnectionInfo>& out) { out = world().conns; }
Status ConnectionCollector::close_tcp_connection(uint32_t, uint16_t lport, uint32_t, uint16_t rport) {
    auto& cs = world().conns;
    cs.erase(std::remove_if(cs.begin(), cs.end(), [&](const NetworkConnectionInfo& c) {
        return c.local_port == lport && c.remote_port == rport;
    }), cs.end());
    return Status::success();
}

void SystemController::set_elevated_privilege_launcher(ElevatedPrivilegeLauncher) noexcept {}
Status SystemController::run_new_task(const std::string&, const std::string&, RunPrivilegeLevel) { return Status::success(); }
Status SystemController::run_new_task(const std::string&, const std::string&, bool) { return Status::success(); }
Status SystemController::open_resource_monitor() { return Status::success(); }
Status SystemController::open_services_mmc() { return Status::success(); }
Status SystemController::search_online(const std::string&) { return Status::success(); }
Status SystemController::relaunch_as_admin(const std::string&) { return Status::success(); }
bool SystemController::try_launch_via_scheduled_task() { return false; }
Status SystemController::sync_auto_elevate_scheduled_task(bool) { return Status::success(); }
bool SystemController::is_replacing_system_task_manager() noexcept { return world().replace_taskmgr; }
Status SystemController::set_replace_system_task_manager(bool enable) { world().replace_taskmgr = enable; return Status::success(); }
bool SystemController::is_file_lock_context_menu_enabled() noexcept { return world().file_lock_ctx; }
Status SystemController::set_file_lock_context_menu_enabled(bool enable) { world().file_lock_ctx = enable; return Status::success(); }
Status SystemController::open_native_task_manager() { return Status::success(); }
std::vector<std::string> SystemController::get_run_mru_history() { return world().run_mru; }
void SystemController::record_run_mru_history(const std::string& cmd) { world().run_mru.insert(world().run_mru.begin(), cmd); }
Result<std::vector<uint32_t>> SystemController::find_file_locking_pids(const std::string& path) {
    if (path.empty()) return Result<std::vector<uint32_t>>::error(ErrorCode::InvalidArgument, 0, "Empty path");
    return Result<std::vector<uint32_t>>::success({8840, 19404});
}
SystemController::MemoryPurgeResult SystemController::purge_system_memory(MemoryPurgeAction) {
    MemoryPurgeResult r{};
    r.status = Status::success();
    r.before_available_bytes = world().perf.memory.available_bytes;
    r.freed_bytes = 512ULL * 1024 * 1024;
    r.after_available_bytes = r.before_available_bytes + r.freed_bytes;
    return r;
}
Status SystemController::remove_bluetooth_device(const std::string& mac) {
    auto& ds = world().perf.bluetooth.devices;
    ds.erase(std::remove_if(ds.begin(), ds.end(), [&](const BluetoothDeviceInfo& d) { return d.address == mac; }), ds.end());
    return Status::success();
}
std::vector<SystemController::PowerPlanInfo> SystemController::list_power_plans() { return world().power_plans; }
Status SystemController::set_active_power_plan(const std::string& guid) {
    for (auto& p : world().power_plans) p.active = (p.guid == guid);
    return Status::success();
}
bool SystemController::enable_debug_privilege() noexcept { return true; }
bool SystemController::is_elevated() noexcept { return true; }

// ==================== Updater / WslManager / ProcessEtwMonitor ====================
SemVer Updater::parse_semver(const std::string&) { return {}; }
int Updater::compare_semver(const SemVer&, const SemVer&) noexcept { return 0; }
bool Updater::is_newer_version(const std::string&, const std::string&) { return false; }
std::string Updater::mirror_prefix_for(const UpdateProxyConfig&) { return {}; }
std::string Updater::apply_mirror_url(const std::string& u, const UpdateProxyConfig&) { return u; }
std::string Updater::parse_sha256_from_sums(const std::string&, const std::string&) { return {}; }
std::string Updater::extract_release_notes_from_atom(const std::string&, const std::string&) { return {}; }
UpdateCheckResult Updater::check_for_updates(const UpdateProxyConfig&, const std::atomic<bool>*) {
    UpdateCheckResult r{};
    r.ok = true;
    r.has_update = false;
    r.current_version = current_version();
    return r;
}
UpdateDownloadResult Updater::download_release(const UpdateReleaseInfo&, const UpdateProxyConfig&, ProgressCallback, const std::atomic<bool>*) {
    return {};
}
std::string Updater::compute_file_sha256(const std::string&) { return {}; }
bool Updater::launch_apply_update(const std::string&, std::string*) { return false; }
bool Updater::handle_update_cli(int, char**) { return false; }

WslManager::WslManager() = default;
WslManager::~WslManager() = default;
WslProbeResult WslManager::probe_wsl2_status(bool) { return {}; }
WslSnapshot WslManager::collect_snapshot(uint64_t, const std::vector<WslDistroInfo>&) { return {}; }
void WslManager::prewarm() {}
bool WslManager::try_disconnect() { return true; }
void WslManager::disconnect() {}
Status WslManager::send_signal(uint32_t, int, bool) { return Status::success(); }
Status WslManager::drop_caches() { return Status::success(); }
Status WslManager::terminate_distro(const std::string&) { return Status::success(); }
Status WslManager::shutdown_all() { return Status::success(); }
Status WslManager::open_distro_terminal(const std::string&) { return Status::success(); }

struct ProcessEtwMonitor::Impl {
    uint32_t pid = 0;
    uint32_t mask = EtwCat_FileIo | EtwCat_ThreadModule | EtwCat_NetDns;
    bool paused = false;
};
ProcessEtwMonitor::ProcessEtwMonitor(uint32_t pid) : impl_(std::make_unique<Impl>()) { impl_->pid = pid; }
ProcessEtwMonitor::~ProcessEtwMonitor() = default;
uint32_t ProcessEtwMonitor::pid() const noexcept { return impl_->pid; }
void ProcessEtwMonitor::set_enabled_mask(uint32_t m) { impl_->mask = m; }
uint32_t ProcessEtwMonitor::enabled_mask() const noexcept { return impl_->mask; }
void ProcessEtwMonitor::set_paused(bool p) noexcept { impl_->paused = p; }
bool ProcessEtwMonitor::is_paused() const noexcept { return impl_->paused; }
void ProcessEtwMonitor::clear() {}
void ProcessEtwMonitor::refresh_threads_and_modules() {}
void ProcessEtwMonitor::set_data_ready_callback(std::function<void()>) {}
ProcessEtwSnapshot ProcessEtwMonitor::snapshot() const {
    ProcessEtwSnapshot s{};
    s.enabled_mask = impl_->mask;
    s.kernel_active = true;
    s.user_active = true;
    s.status_message = "Simulated ETW stream (WASM Live Demo)";
    s.total_events = 42;
    s.data_seq = world().seq;
    s.file_aggs = {{"C:\\Users\\User\\AppData\\Local\\cache.db", 124, 38, 4, 2400000, 840000}};
    s.threads = {{1001, 8, 0x7FF700102040ULL, "main_worker", "Running"}, {1002, 8, 0x7FF700108110ULL, "ui_render", "Running"}};
    s.modules = {{"ntdll.dll", "C:\\Windows\\System32\\ntdll.dll", 0x7FF9049D0000ULL, 2100000, false},
                 {"kernel32.dll", "C:\\Windows\\System32\\kernel32.dll", 0x7FF903200000ULL, 820000, false}};
    s.net_flows = {{"TCP", "192.168.1.42:54312", "142.250.190.46:443", "ESTABLISHED", 48200, 312400, 94}};
    s.dns_events = {{"08:50:12", "api.github.com", "A", "140.82.114.6", 0}};
    return s;
}

} // namespace ktm
