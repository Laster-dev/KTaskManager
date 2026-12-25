// KTaskManager WebAssembly Live Interactive Demo
// Built with the real C++20 KerneTile (KTUI) UI framework + simulated telemetry backend.

#include <kernetile.hpp>
#include "context_menu_kit.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

#ifndef KTM_APP_VERSION
#define KTM_APP_VERSION "0.7.0"
#endif

namespace {

using namespace ktui;

// Fluent 2 SVG icons for navigation & status badges
constexpr const char* kNavProcesses =
    "M3.75 4A1.75 1.75 0 0 0 2 5.75v12.5C2 19.22 2.78 20 3.75 20h16.5c.97 0 1.75-.78 1.75-1.75V5.75C22 4.78 21.22 4 20.25 4H3.75ZM3.5 5.75c0-.14.11-.25.25-.25h16.5c.14 0 .25.11.25.25V8.5h-17V5.75Zm0 4.25h5v8.5H3.75a.25.25 0 0 1-.25-.25V10Zm6.5 0h10.5v8.25a.25.25 0 0 1-.25.25H10V10Z";
constexpr const char* kNavPerf =
    "M3.75 4.5A1.75 1.75 0 0 0 2 6.25v11.5c0 .97.78 1.75 1.75 1.75h16.5c.97 0 1.75-.78 1.75-1.75V6.25c0-.97-.78-1.75-1.75-1.75H3.75ZM3.5 6.25a.25.25 0 0 1 .25-.25h16.5a.25.25 0 0 1 .25.25v11.5a.25.25 0 0 1-.25.25H3.75a.25.25 0 0 1-.25-.25V6.25Zm6.03 1.88a.75.75 0 0 1 .72.52l1.82 5.46 1.24-2.85a.75.75 0 0 1 .69-.45h3.25a.75.75 0 0 1 0 1.5h-2.76l-1.79 4.1a.75.75 0 0 1-1.4-.06L9.45 10.8l-1.01 2.26a.75.75 0 0 1-.69.44H5.75a.75.75 0 0 1 0-1.5h1.51l1.56-3.48a.75.75 0 0 1 .71-.39Z";
constexpr const char* kNavDetails =
    "M4.5 6.25a.75.75 0 0 1 .75-.75h13.5a.75.75 0 0 1 0 1.5H5.25a.75.75 0 0 1-.75-.75Zm0 5.75a.75.75 0 0 1 .75-.75h13.5a.75.75 0 0 1 0 1.5H5.25a.75.75 0 0 1-.75-.75Zm0 5.75a.75.75 0 0 1 .75-.75h13.5a.75.75 0 0 1 0 1.5H5.25a.75.75 0 0 1-.75-.75Z";
constexpr const char* kNavConnections =
    "M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20Zm6.86 6h-3.17a14.4 14.4 0 0 0-1.38-3.83A8.53 8.53 0 0 1 18.86 8ZM12 3.55c.86 1.07 1.63 2.63 2.09 4.45H9.91c.46-1.82 1.23-3.38 2.09-4.45ZM3.5 12c0-.87.13-1.71.37-2.5h3.55a16.8 16.8 0 0 0 0 5H3.87A8.45 8.45 0 0 1 3.5 12Zm1.64 4h3.17c.35 1.4.82 2.7 1.38 3.83A8.53 8.53 0 0 1 5.14 16Zm3.17-8H5.14a8.53 8.53 0 0 1 4.55-3.83A14.4 14.4 0 0 0 8.31 8ZM12 20.45c-.86-1.07-1.63-2.63-2.09-4.45h4.18c-.46 1.82-1.23 3.38-2.09 4.45Zm2.39-5.95H9.61a15.3 15.3 0 0 1 0-5h4.78a15.3 15.3 0 0 1 0 5Zm-.08 5.33c.56-1.13 1.03-2.43 1.38-3.83h3.17a8.53 8.53 0 0 1-4.55 3.83Zm2.27-5.33a16.8 16.8 0 0 0 0-5h3.55c.24.79.37 1.63.37 2.5s-.13 1.71-.37 2.5h-3.55Z";
constexpr const char* kNavSettings =
    "M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7ZM10 12a2 2 0 1 1 4 0 2 2 0 0 1-4 0Zm2-9a1.5 1.5 0 0 1 1.48 1.26l.2 1.24c.54.15 1.06.36 1.54.64l1.02-.73a1.5 1.5 0 0 1 1.94.16l1.25 1.25a1.5 1.5 0 0 1 .16 1.94l-.73 1.02c.28.48.49 1 .64 1.54l1.24.2A1.5 1.5 0 0 1 21 12v1.77a1.5 1.5 0 0 1-1.26 1.48l-1.24.2a6.9 6.9 0 0 1-.64 1.54l.73 1.02a1.5 1.5 0 0 1-.16 1.94l-1.25 1.25a1.5 1.5 0 0 1-1.94.16l-1.02-.73c-.48.28-1 .49-1.54.64l-.2 1.24A1.5 1.5 0 0 1 12 21h-1.77a1.5 1.5 0 0 1-1.48-1.26l-.2-1.24a6.9 6.9 0 0 1-1.54-.64l-1.02.73a1.5 1.5 0 0 1-1.94-.16l-1.25-1.25a1.5 1.5 0 0 1-.16-1.94l.73-1.02a6.9 6.9 0 0 1-.64-1.54l-1.24-.2A1.5 1.5 0 0 1 3 12v-1.77a1.5 1.5 0 0 1 1.26-1.48l1.24-.2c.15-.54.36-1.06.64-1.54l-.73-1.02a1.5 1.5 0 0 1 .16-1.94l1.25-1.25a1.5 1.5 0 0 1 1.94-.16l1.02.73c.48-.28 1-.49 1.54-.64l.2-1.24A1.5 1.5 0 0 1 12 3Z";
constexpr const char* kLeafSvg =
    "M19.2 4.3a.75.75 0 0 0-.7-.2c-5.4 1.1-9.6 3.7-11.8 7.5-1.4 2.4-1.6 4.7-1.2 6.6-.7.6-1.2 1.2-1.6 1.8a.75.75 0 1 0 1.24.85c.4-.58.95-1.18 1.65-1.73 1.7.48 3.94.43 6.26-.87 3.85-2.16 6.2-6.25 6.82-13.2a.75.75 0 0 0-.67-.85Z";

#if defined(__EMSCRIPTEN__)
EM_JS(void, web_copy_clipboard, (const char* utf8), {
    try {
        var s = UTF8ToString(utf8);
        if (navigator.clipboard && navigator.clipboard.writeText) {
            navigator.clipboard.writeText(s);
        }
    } catch (_) {}
});
#else
void web_copy_clipboard(const char*) {}
#endif

enum class SigState : uint8_t { Valid = 0, Unsigned = 1, Invalid = 2 };
enum class ProcCat : uint8_t { App = 0, Background = 1, Windows = 2 };

struct MockProc {
    uint32_t pid = 0;
    std::string name;
    std::string display;
    std::string path;
    std::string cmdline;
    std::string user = "DESKTOP\\User";
    std::string gpu_engine;
    ProcCat cat = ProcCat::App;
    SigState sig = SigState::Valid;
    bool elevated = false;
    bool efficiency = false;
    bool suspended = false;
    int priority = 3;      // 0=Realtime..5=Low
    int io_priority = 1;   // 0=High,1=Normal,2=Low,3=VeryLow
    int mem_priority = 0;  // 0=Normal..4=VeryLow
    uint32_t affinity = 0xFFFF; // 16 logical cores
    double base_cpu = 0.0;
    double cpu = 0.0;
    double mem_mb = 0.0;
    double disk_mbs = 0.0;
    double net_mbps = 0.0;
    double gpu = 0.0;
    int sub_count = 1;
};

struct MockService {
    std::string name;
    uint32_t pid;
    std::string desc;
    bool running;
    std::string group;
};

struct MockConn {
    std::string proto;
    std::string proc;
    uint32_t pid;
    std::string local;
    std::string remote;
    std::string state;
};

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

std::string fmt_pct(double v) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.1f%%", v);
    return b;
}

std::string fmt_mb(double mb) {
    char b[32];
    if (mb >= 1024.0) std::snprintf(b, sizeof(b), "%.2f GB", mb / 1024.0);
    else std::snprintf(b, sizeof(b), "%.1f MB", mb);
    return b;
}

std::string fmt_disk(double mbs) {
    char b[32];
    if (mbs < 0.05) return "0 MB/s";
    std::snprintf(b, sizeof(b), "%.1f MB/s", mbs);
    return b;
}

std::string fmt_net(double mbps) {
    char b[32];
    if (mbps < 0.05) return "0 Mbps";
    std::snprintf(b, sizeof(b), "%.1f Mbps", mbps);
    return b;
}

struct DemoState {
    std::unique_ptr<Application> app;
    std::shared_ptr<Window> window;

    State<uint64_t> rev{0};
    State<std::string> nav_selected{"processes"};
    State<std::string> search_query{""};
    State<bool> is_dark{true};
    State<bool> is_zh{true};
    State<bool> paused{false};
    State<bool> sig_check{true};
    State<int> view_mode{0}; // 0=Grouped, 1=Flat
    State<std::string> perf_selected{"cpu"};

    uint32_t rng_state = 0x13579BDFu;
    uint64_t tick_count = 0;

    std::vector<MockProc> procs;
    std::vector<MockService> services;
    std::vector<MockConn> conns;

    std::vector<uint32_t> proc_row_pids;
    std::vector<uint32_t> detail_row_pids;
    std::vector<std::string> service_row_names;

    // 60-point performance histories
    std::deque<float> cpu_hist;
    std::deque<float> mem_hist;
    std::deque<float> disk_hist;
    std::deque<float> net_hist;
    std::deque<float> gpu_hist;
    std::deque<float> npu_hist;

    double total_cpu = 14.2;
    double total_mem_gb = 15.8;
    double total_disk_pct = 4.0;
    double total_net_mbps = 18.4;
    double total_gpu_pct = 9.5;
    double total_npu_pct = 3.2;

    const char* tr(const char* zh, const char* en) const {
        return is_zh.get() ? zh : en;
    }

    double rand01() {
        uint32_t x = rng_state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rng_state = x;
        return static_cast<double>(x & 0xFFFFu) / 65535.0;
    }

    void reset_mock_data() {
        procs = {
            {10420, "KTaskManager.exe", "KTaskManager.exe", "C:\\Tools\\KTaskManager.exe", "C:\\Tools\\KTaskManager.exe", "DESKTOP\\User", "GPU 0 - 3D", ProcCat::App, SigState::Valid, true, false, false, 3, 1, 0, 0xFFFF, 0.4, 0.4, 34.2, 0.0, 0.0, 0.8, 1},
            {14288, "Antigravity.exe", "Antigravity (18)", "C:\\Users\\User\\AppData\\Local\\Antigravity\\Antigravity.exe", "\"Antigravity.exe\" --gpu-sandbox", "DESKTOP\\User", "GPU 0 - 3D", ProcCat::App, SigState::Valid, false, true, false, 3, 1, 0, 0xFFFF, 2.6, 2.6, 912.4, 0.4, 1.8, 1.4, 18},
            {8840, "Code.exe", "Visual Studio Code (24)", "C:\\Users\\User\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe", "\"Code.exe\" D:\\KTaskManager", "DESKTOP\\User", "GPU 0 - 3D", ProcCat::App, SigState::Valid, false, false, false, 3, 1, 0, 0xFFFF, 3.8, 3.8, 1340.0, 1.2, 0.4, 2.1, 24},
            {6120, "chrome.exe", "Google Chrome (14)", "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", "\"chrome.exe\" --profile-directory=Default", "DESKTOP\\User", "GPU 0 - Video Decode", ProcCat::App, SigState::Valid, false, true, false, 3, 1, 0, 0xFFFF, 2.1, 2.1, 1180.5, 0.3, 11.2, 3.6, 14},
            {9512, "msedge.exe", "Microsoft Edge (11)", "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe", "\"msedge.exe\"", "DESKTOP\\User", "GPU 0 - 3D", ProcCat::App, SigState::Valid, false, true, false, 3, 1, 0, 0xFFFF, 1.1, 1.1, 648.2, 0.1, 2.4, 0.9, 11},
            {18320, "WeChat.exe", "微信 (8)", "C:\\Program Files\\Tencent\\WeChat\\WeChat.exe", "\"WeChat.exe\"", "DESKTOP\\User", "", ProcCat::App, SigState::Valid, false, false, false, 3, 1, 0, 0xFFFF, 0.5, 0.5, 296.4, 0.1, 0.3, 0.0, 8},
            {19404, "local_dev_tool.exe", "local_dev_tool.exe", "D:\\Projects\\local_dev_tool.exe", "D:\\Projects\\local_dev_tool.exe --watch", "DESKTOP\\User", "", ProcCat::App, SigState::Unsigned, false, false, false, 3, 1, 0, 0xFFFF, 1.4, 1.4, 142.8, 0.6, 0.2, 0.0, 1},
            {21096, "forged_sample.exe", "forged_sample.exe", "D:\\Sandbox\\forged_sample.exe", "D:\\Sandbox\\forged_sample.exe --test", "DESKTOP\\User", "", ProcCat::App, SigState::Invalid, false, false, false, 3, 1, 0, 0xFFFF, 0.8, 0.8, 68.5, 0.0, 0.0, 0.0, 1},
            {5240, "explorer.exe", "文件资源管理器", "C:\\Windows\\explorer.exe", "C:\\Windows\\explorer.exe", "DESKTOP\\User", "GPU 0 - 3D", ProcCat::App, SigState::Valid, false, false, false, 3, 1, 0, 0xFFFF, 0.4, 0.4, 118.2, 0.0, 0.0, 0.4, 1},
            {15900, "ai_runtime.exe", "Local AI Runtime (NPU)", "C:\\Program Files\\AI\\ai_runtime.exe", "\"ai_runtime.exe\" --device=npu", "DESKTOP\\User", "NPU 0 - Compute", ProcCat::Background, SigState::Valid, false, false, false, 3, 1, 0, 0xFFFF, 1.5, 1.5, 420.0, 0.2, 0.0, 3.2, 2},
            {4420, "vmmemWSL", "VmmemWSL (Ubuntu-24.04)", "C:\\Windows\\System32\\vmmem", "vmmemWSL", "SYSTEM", "", ProcCat::Background, SigState::Valid, true, false, false, 3, 1, 0, 0xFFFF, 0.9, 0.9, 1840.0, 0.3, 0.5, 0.0, 1},
            {2180, "SearchHost.exe", "搜索", "C:\\Windows\\SystemApps\\MicrosoftWindows.Client.CBS\\SearchHost.exe", "SearchHost.exe", "DESKTOP\\User", "", ProcCat::Background, SigState::Valid, false, true, false, 3, 1, 0, 0xFFFF, 0.1, 0.1, 74.2, 0.0, 0.0, 0.0, 3},
            {1120, "dwm.exe", "桌面窗口管理器", "C:\\Windows\\System32\\dwm.exe", "dwm.exe", "DWM-1", "GPU 0 - 3D", ProcCat::Windows, SigState::Valid, true, false, false, 1, 0, 0, 0xFFFF, 0.6, 0.6, 164.0, 0.0, 0.0, 1.2, 1},
            {784, "svchost.exe", "服务主机: 本地系统 (12)", "C:\\Windows\\System32\\svchost.exe", "svchost.exe -k netsvcs", "SYSTEM", "", ProcCat::Windows, SigState::Valid, true, false, false, 3, 1, 0, 0xFFFF, 0.3, 0.3, 92.6, 0.2, 0.4, 0.0, 12},
            {4, "System", "NT Kernel & System", "C:\\Windows\\System32\\ntoskrnl.exe", "", "SYSTEM", "", ProcCat::Windows, SigState::Valid, true, false, false, 1, 0, 0, 0xFFFF, 0.5, 0.5, 112.0, 1.1, 0.0, 0.0, 1}
        };

        services = {
            {"EventLog", 784, "Windows Event Log", true, "LocalServiceNetworkRestricted"},
            {"Dhcp", 784, "DHCP Client", true, "LocalServiceNetworkRestricted"},
            {"Dnscache", 784, "DNS Client", true, "NetworkService"},
            {"WinDefend", 3212, "Microsoft Defender Antivirus Service", true, "WinDefend"},
            {"WslService", 4420, "WSL Service", true, ""},
            {"Spooler", 0, "Print Spooler", false, ""},
            {"wuauserv", 0, "Windows Update", false, "netsvcs"}
        };

        conns = {
            {"TCP", "chrome.exe", 6120, "192.168.1.42:54312", "142.250.190.46:443", "ESTABLISHED"},
            {"TCP", "Antigravity.exe", 14288, "192.168.1.42:54388", "34.117.59.81:443", "ESTABLISHED"},
            {"TCP", "Code.exe", 8840, "127.0.0.1:5173", "0.0.0.0:0", "LISTENING"},
            {"TCP", "local_dev_tool.exe", 19404, "127.0.0.1:8080", "0.0.0.0:0", "LISTENING"},
            {"TCP", "WeChat.exe", 18320, "192.168.1.42:54109", "101.91.42.198:443", "ESTABLISHED"},
            {"UDP", "svchost.exe", 784, "0.0.0.0:5353", "*:*", ""}
        };

        cpu_hist.assign(60, 12.0f);
        mem_hist.assign(60, 49.0f);
        disk_hist.assign(60, 3.0f);
        net_hist.assign(60, 14.0f);
        gpu_hist.assign(60, 9.0f);
        npu_hist.assign(60, 3.0f);
        for (int i = 0; i < 60; ++i) {
            float wave = std::sin(i * 0.22f) * 4.5f;
            cpu_hist[i] = std::clamp(14.0f + wave + static_cast<float>(rand01() * 5.0 - 2.5), 2.0f, 95.0f);
            mem_hist[i] = std::clamp(49.0f + std::sin(i * 0.08f) * 1.5f, 20.0f, 92.0f);
            disk_hist[i] = std::clamp(3.0f + (i % 13 == 0 ? 18.0f : static_cast<float>(rand01() * 4.0)), 0.0f, 95.0f);
            net_hist[i] = std::clamp(12.0f + std::cos(i * 0.3f) * 7.0f + static_cast<float>(rand01() * 6.0), 0.0f, 95.0f);
            gpu_hist[i] = std::clamp(9.0f + std::sin(i * 0.17f) * 3.5f + static_cast<float>(rand01() * 3.0), 1.0f, 95.0f);
            npu_hist[i] = std::clamp(3.0f + (i % 19 == 0 ? 22.0f : static_cast<float>(rand01() * 2.5)), 0.0f, 95.0f);
        }
    }

    void tick() {
        if (paused.get()) return;
        ++tick_count;
        double sum_cpu = 0.0, sum_mem = 0.0, sum_disk = 0.0, sum_net = 0.0, sum_gpu = 0.0, sum_npu = 0.0;
        for (auto& p : procs) {
            if (p.suspended) {
                p.cpu = 0.0;
                p.disk_mbs = 0.0;
                p.net_mbps = 0.0;
                p.gpu = 0.0;
            } else {
                double jitter = (rand01() - 0.48) * 1.4;
                double spike = (rand01() > 0.94) ? rand01() * 4.5 : 0.0;
                p.cpu = std::clamp(p.base_cpu + jitter + spike, 0.0, 48.0);
                p.mem_mb = std::max(12.0, p.mem_mb + (rand01() - 0.5) * 3.2);
                p.disk_mbs = std::max(0.0, p.disk_mbs * 0.65 + (rand01() > 0.72 ? rand01() * 3.5 : 0.0));
                p.net_mbps = std::max(0.0, p.net_mbps * 0.7 + (rand01() > 0.65 ? rand01() * 5.0 : 0.0));
                if (!p.gpu_engine.empty()) {
                    p.gpu = std::clamp(p.gpu * 0.7 + rand01() * 3.8, 0.0, 42.0);
                }
            }
            sum_cpu += p.cpu;
            sum_mem += p.mem_mb;
            sum_disk += p.disk_mbs;
            sum_net += p.net_mbps;
            if (p.gpu_engine.rfind("NPU", 0) == 0) sum_npu += p.gpu;
            else sum_gpu += p.gpu;
        }
        total_cpu = std::clamp(sum_cpu, 1.5, 99.0);
        total_mem_gb = std::clamp(8.5 + sum_mem / 1024.0, 4.0, 31.2);
        total_disk_pct = std::clamp(sum_disk * 2.2, 0.0, 100.0);
        total_net_mbps = sum_net;
        total_gpu_pct = std::clamp(sum_gpu, 0.5, 100.0);
        total_npu_pct = std::clamp(sum_npu, 0.0, 100.0);

        auto push_hist = [](std::deque<float>& q, float v) {
            if (q.size() >= 60) q.pop_front();
            q.push_back(v);
        };
        push_hist(cpu_hist, static_cast<float>(total_cpu));
        push_hist(mem_hist, static_cast<float>(total_mem_gb / 32.0 * 100.0));
        push_hist(disk_hist, static_cast<float>(total_disk_pct));
        push_hist(net_hist, static_cast<float>(std::min(100.0, total_net_mbps * 2.5)));
        push_hist(gpu_hist, static_cast<float>(total_gpu_pct));
        push_hist(npu_hist, static_cast<float>(total_npu_pct));

        rev.set(rev.get() + 1);
    }

    MockProc* find_proc(uint32_t pid) {
        for (auto& p : procs) if (p.pid == pid) return &p;
        return nullptr;
    }
};

std::unique_ptr<DemoState> g_demo;

MenuFlyoutItem make_demo_copy_item(DemoState& st, const MockProc* p) {
    auto mk = [&st](const char* label, std::string val) {
        std::string title(label);
        return MenuFlyoutItem(label)
            .disabled(val.empty())
            .on_click([&st, val = std::move(val), title = std::move(title)]() {
                web_copy_clipboard(val.c_str());
                Toast(st.tr("已复制到剪贴板", "Copied to clipboard"))
                    .title(title)
                    .severity(ToastSeverity::Success)
                    .show();
            });
    };
    return MenuFlyoutItem(st.tr("复制", "Copy"))
        .svg(ktm::ui::menu_icons::kCopy)
        .sub_items({
            mk(st.tr("进程名称", "Process name"), p ? p->name : ""),
            mk("PID", p ? std::to_string(p->pid) : ""),
            mk(st.tr("文件路径", "File path"), p ? p->path : ""),
            mk(st.tr("命令行", "Command line"), p ? p->cmdline : ""),
            mk(st.tr("用户名", "User name"), p ? p->user : "")
        });
}

MenuFlyoutItem make_demo_priority_cores_item(DemoState& st, uint32_t pid) {
    auto* p = st.find_proc(pid);
    auto tab_sig = std::make_shared<State<int>>(0);
    auto prio_sig = std::make_shared<State<int>>(p ? p->priority : 3);
    auto io_sig = std::make_shared<State<int>>(p ? p->io_priority : 1);
    auto mem_sig = std::make_shared<State<int>>(p ? p->mem_priority : 0);
    auto mask_sig = std::make_shared<State<uint32_t>>(p ? p->affinity : 0xFFFFu);

    std::vector<PivotItem> tabs;
    tabs.emplace_back(st.tr("进程", "Process"));
    tabs.emplace_back("I/O");
    tabs.emplace_back(st.tr("内存", "Memory"));
    tabs.emplace_back(st.tr("CPU 核心", "CPU cores"));

    auto build_radio = [](std::shared_ptr<State<int>> sig, std::vector<std::string> opts, std::function<void(int)> on_sel) -> WidgetPtr {
        std::vector<RadioOption> ropts;
        ropts.reserve(opts.size());
        for (int i = 0; i < static_cast<int>(opts.size()); ++i) {
            ropts.emplace_back(i, std::move(opts[static_cast<size_t>(i)]));
        }
        return Box {
            RadioGroup(std::move(ropts))
                .font_size(12.5f)
                .spacing(2.0f)
                .bind_two_way(*sig)
                .on_change([sig, on_sel = std::move(on_sel)](int idx) {
                    sig->set(idx);
                    on_sel(idx);
                })
        }.padding(EdgeInsets(4.0f, 6.0f, 4.0f, 6.0f));
    };

    auto panel = Pivot(std::move(tabs))
        .selected_index(0)
        .header_height(28.0f)
        .width(232.0f)
        .content_builder([&st, pid, prio_sig, io_sig, mem_sig, mask_sig, build_radio](int idx) -> WidgetPtr {
            if (idx == 0) {
                return build_radio(prio_sig, {
                    st.tr("实时", "Realtime"), st.tr("高", "High"), st.tr("高于正常", "Above normal"),
                    st.tr("正常", "Normal"), st.tr("低于正常", "Below normal"), st.tr("低", "Low")
                }, [&st, pid](int v) {
                    if (auto* pr = st.find_proc(pid)) {
                        pr->priority = v;
                        st.rev.set(st.rev.get() + 1);
                    }
                });
            }
            if (idx == 1) {
                return build_radio(io_sig, {
                    st.tr("高", "High"), st.tr("正常", "Normal"), st.tr("低", "Low"), st.tr("非常低", "Very low")
                }, [&st, pid](int v) {
                    if (auto* pr = st.find_proc(pid)) pr->io_priority = v;
                });
            }
            if (idx == 2) {
                return build_radio(mem_sig, {
                    st.tr("正常", "Normal"), st.tr("低于正常", "Below normal"), st.tr("中", "Medium"),
                    st.tr("低", "Low"), st.tr("非常低", "Very low")
                }, [&st, pid](int v) {
                    if (auto* pr = st.find_proc(pid)) pr->mem_priority = v;
                });
            }
            // CPU cores grid (16 cores)
            std::vector<WidgetPtr> rows;
            for (int r = 0; r < 4; ++r) {
                std::vector<WidgetPtr> cols;
                for (int c = 0; c < 4; ++c) {
                    int core = r * 4 + c;
                    uint32_t bit = 1u << core;
                    bool on = (mask_sig->get() & bit) != 0;
                    cols.push_back(
                        Box {
                            ToggleButton(std::to_string(core))
                                .checked(on)
                                .on_change([&st, pid, mask_sig, bit](bool ch) {
                                    uint32_t cur = mask_sig->get();
                                    uint32_t next = ch ? (cur | bit) : (cur & ~bit);
                                    if (next == 0) return;
                                    mask_sig->set(next);
                                    if (auto* pr = st.find_proc(pid)) pr->affinity = next;
                                })
                        }.width(44.0f).height(24.0f)
                    );
                }
                rows.push_back(HStack(std::move(cols)).spacing(4.0f));
            }
            return Box {
                VStack(std::move(rows)).spacing(4.0f)
            }.padding(EdgeInsets(6.0f, 6.0f, 6.0f, 6.0f));
        });

    return MenuFlyoutItem(st.tr("优先级与核心", "Priority & cores"))
        .svg(ktm::ui::menu_icons::kPriority)
        .sub_items({ MenuFlyoutItem::widget(std::move(panel)) });
}

void draw_waveform(PaintContext& ctx, Vec2 sz, const std::deque<float>& hist, Color stroke, Color fill, bool draw_grid) {
    const Rect r = Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y);
    ctx.draw_rect(r, Color{stroke.r, stroke.g, stroke.b, 0.06f}, 6.0f, 0.0f);
    ctx.draw_rect(r, Color{stroke.r, stroke.g, stroke.b, 0.35f}, 6.0f, 1.0f);

    const float rx = r.min_x;
    const float ry = r.min_y;
    const float rw = r.width();
    const float rh = r.height();

    if (draw_grid) {
        Color gc{stroke.r, stroke.g, stroke.b, 0.14f};
        for (int i = 1; i < 4; ++i) {
            float y = ry + rh * (i / 4.0f);
            ctx.draw_line(PointF{rx + 1.0f, y}, PointF{rx + rw - 1.0f, y}, gc, 1.0f);
        }
        for (int i = 1; i < 6; ++i) {
            float x = rx + rw * (i / 6.0f);
            ctx.draw_line(PointF{x, ry + 1.0f}, PointF{x, ry + rh - 1.0f}, gc, 1.0f);
        }
    }

    if (hist.size() < 2) return;
    const size_t n = hist.size();
    const float dx = (rw - 2.0f) / static_cast<float>(n - 1);
    std::vector<PointF> pts;
    pts.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        float x = rx + 1.0f + dx * static_cast<float>(i);
        float t = std::clamp(hist[i] / 100.0f, 0.0f, 1.0f);
        float y = ry + rh - 2.0f - t * (rh - 4.0f);
        pts.push_back(PointF{x, y});
    }
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        float x0 = pts[i].x;
        float x1 = pts[i + 1].x;
        float top = std::min(pts[i].y, pts[i + 1].y);
        float bot = ry + rh - 1.0f;
        if (bot > top) {
            ctx.draw_rect(Rect::from_xywh(x0, top, std::max(1.0f, x1 - x0 + 0.5f), bot - top), fill);
        }
        ctx.draw_line(pts[i], pts[i + 1], stroke, 1.8f);
    }
}

WidgetPtr build_processes_view(DemoState& st) {
    auto update_grid = [&st](RenderDataGrid& grid) {
        const std::string q = to_lower_ascii(st.search_query.get());
        const bool grouped = (st.view_mode.get() == 0);
        const bool check_sig = st.sig_check.get();
        const bool dark = st.is_dark.get();

        std::vector<DataGridColumn> cols;
        cols.push_back(DataGridColumn(st.tr("名称", "Name")).width(230.0f));
        cols.push_back(DataGridColumn(st.tr("状态", "Status")).width(68.0f));
        cols.push_back(DataGridColumn("CPU").summary(fmt_pct(st.total_cpu)).width(74.0f).numeric(true));
        cols.push_back(DataGridColumn(st.tr("内存", "Memory")).summary(fmt_pct(st.total_mem_gb / 32.0 * 100.0)).width(90.0f).numeric(true));
        cols.push_back(DataGridColumn(st.tr("磁盘", "Disk")).summary(fmt_pct(st.total_disk_pct)).width(84.0f).numeric(true));
        cols.push_back(DataGridColumn(st.tr("网络", "Network")).summary(fmt_net(st.total_net_mbps)).width(86.0f).numeric(true));
        cols.push_back(DataGridColumn("GPU").summary(fmt_pct(st.total_gpu_pct)).width(72.0f).numeric(true));
        cols.push_back(DataGridColumn(st.tr("GPU 引擎", "GPU engine")).width(116.0f));
        cols.push_back(DataGridColumn(st.tr("电源使用情况", "Power usage")).width(96.0f));
        grid.set_columns(std::move(cols));

        st.proc_row_pids.clear();
        std::vector<DataGridRow> rows;

        auto make_proc_row = [&](const MockProc& p) -> DataGridRow {
            std::string label = p.display;
            if (p.elevated) label += " [UAC]";
            std::string pwr = (p.cpu > 3.5 || p.gpu > 2.5)
                ? st.tr("高 ↑", "High ↑")
                : ((p.cpu > 1.2 || p.gpu > 0.8) ? st.tr("低 ↑", "Low ↑") : st.tr("非常低", "Very low"));
            DataGridRow r({
                label,
                p.suspended ? st.tr("已暂停", "Suspended") : "",
                fmt_pct(p.cpu),
                fmt_mb(p.mem_mb),
                fmt_disk(p.disk_mbs),
                fmt_net(p.net_mbps),
                fmt_pct(p.gpu),
                p.gpu_engine,
                pwr
            });
            r.id("pid:" + std::to_string(p.pid));

            std::vector<DataGridCellMeta> meta(9);
            if (check_sig && p.sig == SigState::Unsigned) {
                meta[0].text_color = dark ? Color{0.97f, 0.78f, 0.28f, 1.0f} : Color{0.72f, 0.45f, 0.02f, 1.0f};
            } else if (check_sig && p.sig == SigState::Invalid) {
                meta[0].text_color = dark ? Color{0.98f, 0.44f, 0.44f, 1.0f} : Color{0.82f, 0.14f, 0.14f, 1.0f};
            }
            if (p.efficiency) {
                meta[1].icon_svg = kLeafSvg;
                meta[1].icon_tint = Color{0.25f, 0.78f, 0.42f, 1.0f};
            }
            meta[2].heat = static_cast<float>(std::clamp(p.cpu / 18.0, 0.0, 1.0));
            meta[3].heat = static_cast<float>(std::clamp(p.mem_mb / 1500.0, 0.0, 1.0));
            meta[4].heat = static_cast<float>(std::clamp(p.disk_mbs / 5.0, 0.0, 1.0));
            meta[5].heat = static_cast<float>(std::clamp(p.net_mbps / 12.0, 0.0, 1.0));
            meta[6].heat = static_cast<float>(std::clamp(p.gpu / 12.0, 0.0, 1.0));
            r.cell_meta(std::move(meta));
            return r;
        };

        auto matches = [&](const MockProc& p) {
            if (q.empty()) return true;
            return to_lower_ascii(p.display).find(q) != std::string::npos ||
                   to_lower_ascii(p.name).find(q) != std::string::npos ||
                   std::to_string(p.pid).find(q) != std::string::npos;
        };

        if (grouped) {
            const ProcCat cats[3] = {ProcCat::App, ProcCat::Background, ProcCat::Windows};
            const char* titles_zh[3] = {"应用", "后台进程", "Windows 进程"};
            const char* titles_en[3] = {"Apps", "Background processes", "Windows processes"};
            for (int ci = 0; ci < 3; ++ci) {
                std::vector<const MockProc*> bucket;
                for (const auto& p : st.procs) {
                    if (p.cat == cats[ci] && matches(p)) bucket.push_back(&p);
                }
                if (bucket.empty()) continue;
                DataGridRow hdr({st.tr(titles_zh[ci], titles_en[ci]), "", "", "", "", "", "", "", ""});
                hdr.id("grp:" + std::to_string(ci))
                   .is_group_header(true)
                   .group_badge(std::to_string(bucket.size()));
                st.proc_row_pids.push_back(0);
                rows.push_back(std::move(hdr));
                for (const auto* p : bucket) {
                    st.proc_row_pids.push_back(p->pid);
                    rows.push_back(make_proc_row(*p));
                }
            }
        } else {
            for (const auto& p : st.procs) {
                if (!matches(p)) continue;
                st.proc_row_pids.push_back(p.pid);
                rows.push_back(make_proc_row(p));
            }
        }
        grid.set_tree_rows(std::move(rows));
    };

    auto grid = DataGrid()
        .row_height(30.0f)
        .header_height(46.0f)
        .context_menu_builder([&st](const DataGridContextMenuEvent& ev) -> std::vector<MenuFlyoutItem> {
            if (ev.orig_row < 0 || static_cast<size_t>(ev.orig_row) >= st.proc_row_pids.size()) return {};
            uint32_t pid = st.proc_row_pids[static_cast<size_t>(ev.orig_row)];
            if (pid == 0) return {};
            auto* p = st.find_proc(pid);
            if (!p) return {};
            bool is_susp = p->suspended;
            bool is_eff = p->efficiency;
            return {
                MenuFlyoutItem(st.tr("结束任务", "End task"))
                    .svg(ktm::ui::menu_icons::kEndTask)
                    .on_click([&st, pid]() {
                        st.procs.erase(std::remove_if(st.procs.begin(), st.procs.end(),
                            [pid](const MockProc& x) { return x.pid == pid; }), st.procs.end());
                        st.rev.set(st.rev.get() + 1);
                        Toast(st.tr("已模拟结束进程", "Simulated process termination"))
                            .title("PID " + std::to_string(pid))
                            .severity(ToastSeverity::Success)
                            .show();
                    }),
                MenuFlyoutItem(is_susp ? st.tr("恢复进程", "Resume process") : st.tr("暂停进程", "Suspend process"))
                    .svg(is_susp ? ktm::ui::menu_icons::kPlay : ktm::ui::menu_icons::kPause)
                    .on_click([&st, pid]() {
                        if (auto* pr = st.find_proc(pid)) {
                            pr->suspended = !pr->suspended;
                            st.rev.set(st.rev.get() + 1);
                        }
                    }),
                MenuFlyoutItem(st.tr("效率模式", "Efficiency mode"))
                    .is_checkable(true)
                    .checked(is_eff)
                    .on_click([&st, pid]() {
                        if (auto* pr = st.find_proc(pid)) {
                            pr->efficiency = !pr->efficiency;
                            st.rev.set(st.rev.get() + 1);
                        }
                    }),
                make_demo_priority_cores_item(st, pid),
                MenuFlyoutItem::separator(),
                make_demo_copy_item(st, p)
            };
        })
        .bind(st.rev, [update_grid](RenderDataGrid& g, uint64_t) { update_grid(g); })
        .bind(st.search_query, [update_grid](RenderDataGrid& g, const std::string&) { update_grid(g); })
        .bind(st.view_mode, [update_grid](RenderDataGrid& g, int) { update_grid(g); })
        .bind(st.sig_check, [update_grid](RenderDataGrid& g, bool) { update_grid(g); })
        .bind(st.is_zh, [update_grid](RenderDataGrid& g, bool) { update_grid(g); })
        .bind(st.is_dark, [update_grid](RenderDataGrid& g, bool) { update_grid(g); });

    return VStack {
        // Compact Command Bar
        Box {
            HStack {
                Text(st.tr("实时仿真沙盒 · 右键任意行体验原生菜单", "Live WASM Sandbox · Right-click any row for native menus"))
                    .font_size(12.0f)
                    .color(Color{0.62f, 0.65f, 0.72f, 1.0f}),
                Spacer(),
                Button(st.tr("重置数据", "Reset"))
                    .variant(ButtonVariant::Subtle)
                    .size(ButtonSize::Compact)
                    .on_click([&st]() {
                        st.reset_mock_data();
                        st.rev.set(st.rev.get() + 1);
                    }),
                ToggleButton(st.tr("暂停", "Pause"))
                    .checked(st.paused.get())
                    .on_change([&st](bool v) { st.paused.set(v); }),
                SegmentedControl({
                    SegmentedItem("").svg(ktm::ui::menu_icons::kViewGrouped),
                    SegmentedItem("").svg(ktm::ui::menu_icons::kProcessTree)
                })
                .selected_index(st.view_mode.get())
                .on_change([&st](int idx) { st.view_mode.set(idx); })
            }.spacing(8.0f).align_items(AlignItems::Center)
        }.padding(EdgeInsets(6.0f, 12.0f, 6.0f, 12.0f)),
        Expanded { std::move(grid) }
    }.align_items(AlignItems::Stretch);
}

WidgetPtr build_performance_view(DemoState& st) {
    struct DevDesc {
        const char* id;
        const char* title_zh;
        const char* title_en;
        const char* hw;
        Color color;
    };
    static const DevDesc kDevs[] = {
        {"cpu",  "CPU",  "CPU",  "Intel Core Ultra 9 285K", Color{0.22f, 0.68f, 0.98f, 1.0f}},
        {"mem",  "内存", "Memory", "32.0 GB DDR5-6400",     Color{0.68f, 0.42f, 0.96f, 1.0f}},
        {"disk", "磁盘 0", "Disk 0 (NVMe)", "Samsung 990 PRO 2TB", Color{0.25f, 0.78f, 0.45f, 1.0f}},
        {"net",  "WLAN", "Wi-Fi 7", "Intel BE200 320MHz",   Color{0.95f, 0.62f, 0.20f, 1.0f}},
        {"gpu",  "GPU 0", "GPU 0", "NVIDIA RTX 4080 SUPER", Color{0.38f, 0.56f, 0.98f, 1.0f}},
        {"npu",  "NPU 0", "NPU 0", "Intel AI Boost (MCDM)", Color{0.18f, 0.80f, 0.78f, 1.0f}}
    };

    auto get_hist = [&st](const std::string& id) -> const std::deque<float>& {
        if (id == "mem") return st.mem_hist;
        if (id == "disk") return st.disk_hist;
        if (id == "net") return st.net_hist;
        if (id == "gpu") return st.gpu_hist;
        if (id == "npu") return st.npu_hist;
        return st.cpu_hist;
    };

    std::vector<WidgetPtr> sidebar_cards;
    for (const auto& d : kDevs) {
        std::string did = d.id;
        Color col = d.color;
        sidebar_cards.push_back(
            Box {
                HStack {
                    Canvas([&st, did, col, get_hist](PaintContext& ctx, Vec2 sz) {
                        draw_waveform(ctx, sz, get_hist(did), col, Color{col.r, col.g, col.b, 0.16f}, false);
                    }).width(62.0f).height(42.0f),
                    VStack {
                        Text(st.tr(d.title_zh, d.title_en)).font_size(13.0f).font_weight(FontWeight::SemiBold),
                        Text("").font_size(11.5f).color(Color{0.68f, 0.70f, 0.76f, 1.0f})
                            .bind(st.rev, [&st, did](RenderText& t, uint64_t) {
                                if (did == "cpu") t.set_text(fmt_pct(st.total_cpu) + "  5.42 GHz");
                                else if (did == "mem") {
                                    char b[48];
                                    std::snprintf(b, sizeof(b), "%.1f / 32.0 GB (%.0f%%)", st.total_mem_gb, st.total_mem_gb / 32.0 * 100.0);
                                    t.set_text(b);
                                } else if (did == "disk") t.set_text("SSD (NVMe)  " + fmt_pct(st.total_disk_pct));
                                else if (did == "net") t.set_text("↓ " + fmt_net(st.total_net_mbps));
                                else if (did == "gpu") t.set_text(fmt_pct(st.total_gpu_pct) + "  46°C");
                                else t.set_text(fmt_pct(st.total_npu_pct) + "  AI Compute");
                            })
                    }.spacing(2.0f)
                }.spacing(10.0f).align_items(AlignItems::Center)
            }
            .padding(EdgeInsets(8.0f, 10.0f, 8.0f, 10.0f))
            .corner_radius(8.0f)
            .on_click([&st, did]() { st.perf_selected.set(did); })
            .bind(st.perf_selected, [did](auto& b, const std::string& sel) {
                b.set_background_color(sel == did ? Color{0.45f, 0.48f, 0.65f, 0.24f} : Color::transparent());
            })
        );
    }

    auto right_canvas = Canvas([&st, get_hist](PaintContext& ctx, Vec2 sz) {
        const std::string sel = st.perf_selected.get();
        Color col{0.22f, 0.68f, 0.98f, 1.0f};
        for (const auto& d : kDevs) if (sel == d.id) { col = d.color; break; }
        draw_waveform(ctx, sz, get_hist(sel), col, Color{col.r, col.g, col.b, 0.14f}, true);
    }).height(260.0f)
      .bind(st.rev, [](RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
      .bind(st.perf_selected, [](RenderCanvas& c, const std::string&) { c.mark_needs_paint(); });

    return HStack {
        Box {
            ScrollView {
                VStack(std::move(sidebar_cards)).align_items(AlignItems::Stretch).spacing(4.0f)
            }
        }.width(228.0f).padding(EdgeInsets(10.0f, 8.0f, 10.0f, 10.0f)),
        Expanded {
            ScrollView {
                Box {
                    VStack {
                        HStack {
                            Text("CPU").font_size(22.0f).font_weight(FontWeight::SemiBold)
                                .bind(st.perf_selected, [&st](RenderText& t, const std::string& sel) {
                                    for (const auto& d : kDevs) if (sel == d.id) { t.set_text(st.tr(d.title_zh, d.title_en)); break; }
                                }),
                            Spacer(),
                            Text("Intel Core Ultra 9 285K").font_size(13.0f).color(Color{0.65f, 0.68f, 0.74f, 1.0f})
                                .bind(st.perf_selected, [](RenderText& t, const std::string& sel) {
                                    for (const auto& d : kDevs) if (sel == d.id) { t.set_text(d.hw); break; }
                                })
                        }.align_items(AlignItems::Center),
                        std::move(right_canvas),
                        HStack {
                            VStack {
                                Text(st.tr("利用率", "Utilization")).font_size(12.0f).color(Color{0.62f, 0.65f, 0.72f, 1.0f}),
                                Text("14.2%").font_size(22.0f).font_weight(FontWeight::SemiBold).tabular_nums(true)
                                    .bind(st.rev, [&st](RenderText& t, uint64_t) {
                                        const std::string sel = st.perf_selected.get();
                                        if (sel == "mem") t.set_text(fmt_pct(st.total_mem_gb / 32.0 * 100.0));
                                        else if (sel == "disk") t.set_text(fmt_pct(st.total_disk_pct));
                                        else if (sel == "net") t.set_text(fmt_net(st.total_net_mbps));
                                        else if (sel == "gpu") t.set_text(fmt_pct(st.total_gpu_pct));
                                        else if (sel == "npu") t.set_text(fmt_pct(st.total_npu_pct));
                                        else t.set_text(fmt_pct(st.total_cpu));
                                    })
                            }.spacing(2.0f),
                            VStack {
                                Text(st.tr("核心拓扑 / 频率", "Topology / Clock")).font_size(12.0f).color(Color{0.62f, 0.65f, 0.72f, 1.0f}),
                                Text("8P + 16E · 5.42 GHz · 38 W").font_size(15.0f).font_weight(FontWeight::Medium).tabular_nums(true)
                            }.spacing(2.0f),
                            VStack {
                                Text(st.tr("进程 / 线程 / 句柄", "Processes / Threads / Handles")).font_size(12.0f).color(Color{0.62f, 0.65f, 0.72f, 1.0f}),
                                Text("15 · 2,418 · 94,812").font_size(15.0f).font_weight(FontWeight::Medium).tabular_nums(true)
                                    .bind(st.rev, [&st](RenderText& t, uint64_t) {
                                        t.set_text(std::to_string(st.procs.size()) + " · 2,418 · 94,812");
                                    })
                            }.spacing(2.0f)
                        }.spacing(28.0f)
                    }.align_items(AlignItems::Stretch).spacing(14.0f)
                }.padding(EdgeInsets(14.0f, 18.0f, 18.0f, 18.0f))
            }
        }
    }.align_items(AlignItems::Stretch);
}

WidgetPtr build_details_view(DemoState& st) {
    auto update = [&st](RenderDataGrid& g) {
        const std::string q = to_lower_ascii(st.search_query.get());
        g.set_columns({
            DataGridColumn(st.tr("名称", "Name")).width(180.0f),
            DataGridColumn("PID").width(72.0f).numeric(true),
            DataGridColumn(st.tr("状态", "Status")).width(86.0f),
            DataGridColumn(st.tr("用户名", "User name")).width(120.0f),
            DataGridColumn("CPU").width(68.0f).numeric(true),
            DataGridColumn(st.tr("内存", "Memory")).width(90.0f).numeric(true),
            DataGridColumn(st.tr("命令行", "Command line")).width(260.0f)
        });
        st.detail_row_pids.clear();
        std::vector<DataGridRow> rows;
        for (const auto& p : st.procs) {
            if (!q.empty() && to_lower_ascii(p.name).find(q) == std::string::npos && std::to_string(p.pid).find(q) == std::string::npos) continue;
            st.detail_row_pids.push_back(p.pid);
            DataGridRow r({p.name, std::to_string(p.pid), p.suspended ? st.tr("已暂停", "Suspended") : st.tr("正在运行", "Running"), p.user, fmt_pct(p.cpu), fmt_mb(p.mem_mb), p.cmdline});
            r.id("det:" + std::to_string(p.pid));
            rows.push_back(std::move(r));
        }
        g.set_tree_rows(std::move(rows));
    };

    return DataGrid()
        .row_height(28.0f)
        .context_menu_builder([&st](const DataGridContextMenuEvent& ev) -> std::vector<MenuFlyoutItem> {
            if (ev.orig_row < 0 || static_cast<size_t>(ev.orig_row) >= st.detail_row_pids.size()) return {};
            uint32_t pid = st.detail_row_pids[static_cast<size_t>(ev.orig_row)];
            auto* p = st.find_proc(pid);
            if (!p) return {};
            return {
                make_demo_priority_cores_item(st, pid),
                MenuFlyoutItem::separator(),
                make_demo_copy_item(st, p)
            };
        })
        .bind(st.rev, [update](RenderDataGrid& g, uint64_t) { update(g); })
        .bind(st.search_query, [update](RenderDataGrid& g, const std::string&) { update(g); })
        .bind(st.is_zh, [update](RenderDataGrid& g, bool) { update(g); });
}

WidgetPtr build_connections_view(DemoState& st) {
    auto update = [&st](RenderDataGrid& g) {
        const std::string q = to_lower_ascii(st.search_query.get());
        g.set_columns({
            DataGridColumn(st.tr("协议", "Protocol")).width(72.0f),
            DataGridColumn(st.tr("进程名称", "Process")).width(170.0f),
            DataGridColumn("PID").width(72.0f).numeric(true),
            DataGridColumn(st.tr("本地地址", "Local address")).width(170.0f),
            DataGridColumn(st.tr("远程地址", "Remote address")).width(170.0f),
            DataGridColumn(st.tr("状态", "State")).width(110.0f)
        });
        std::vector<DataGridRow> rows;
        for (size_t i = 0; i < st.conns.size(); ++i) {
            const auto& c = st.conns[i];
            if (!q.empty() && to_lower_ascii(c.proc).find(q) == std::string::npos && c.local.find(q) == std::string::npos && c.remote.find(q) == std::string::npos) continue;
            DataGridRow r({c.proto, c.proc, std::to_string(c.pid), c.local, c.remote, c.state});
            r.id("conn:" + std::to_string(i));
            rows.push_back(std::move(r));
        }
        g.set_tree_rows(std::move(rows));
    };

    return DataGrid()
        .row_height(28.0f)
        .bind(st.rev, [update](RenderDataGrid& g, uint64_t) { update(g); })
        .bind(st.search_query, [update](RenderDataGrid& g, const std::string&) { update(g); })
        .bind(st.is_zh, [update](RenderDataGrid& g, bool) { update(g); });
}

WidgetPtr build_settings_view(DemoState& st) {
    return ScrollView {
        Box {
            VStack {
                Text(st.tr("设置 (WASM 在线体验)", "Settings (WASM Live Demo)")).font_size(20.0f).font_weight(FontWeight::SemiBold),
                HStack {
                    Text(st.tr("应用主题", "App theme")).font_size(14.0f),
                    Spacer(),
                    SegmentedControl({
                        SegmentedItem(st.tr("深色", "Dark")),
                        SegmentedItem(st.tr("浅色", "Light"))
                    })
                    .selected_index(st.is_dark.get() ? 0 : 1)
                    .on_change([&st](int idx) {
                        bool dark = (idx == 0);
                        st.is_dark.set(dark);
                        if (st.app) {
                            st.app->set_theme(dark ? Theme::dark() : Theme::light());
                        }
                    })
                }.align_items(AlignItems::Center),
                HStack {
                    Text(st.tr("界面语言", "Language")).font_size(14.0f),
                    Spacer(),
                    SegmentedControl({
                        SegmentedItem("简体中文"),
                        SegmentedItem("English")
                    })
                    .selected_index(st.is_zh.get() ? 0 : 1)
                    .on_change([&st](int idx) { st.is_zh.set(idx == 0); })
                }.align_items(AlignItems::Center),
                HStack {
                    Text(st.tr("校验进程数字签名（未签名标黄 / 伪造标红）", "Verify binary signatures (yellow unsigned / red forged)")).font_size(14.0f),
                    Spacer(),
                    ToggleSwitch()
                        .checked(st.sig_check.get())
                        .on_change([&st](bool v) { st.sig_check.set(v); })
                }.align_items(AlignItems::Center),
                Text(std::string("KTaskManager v") + KTM_APP_VERSION + " · KerneTile C++20 WebAssembly Demo")
                    .font_size(12.5f)
                    .color(Color{0.62f, 0.65f, 0.72f, 1.0f})
            }.align_items(AlignItems::Stretch).spacing(16.0f)
        }.padding(EdgeInsets(20.0f, 24.0f, 20.0f, 24.0f))
    };
}

} // namespace

int main() {
    g_demo = std::make_unique<DemoState>();
    auto& st = *g_demo;
    st.reset_mock_data();

    st.app = std::make_unique<Application>(create_platform_backend(false));
    WindowDesc desc;
    desc.title = std::string("KTaskManager v") + KTM_APP_VERSION + " (WASM Live Demo)";
    desc.size = Vec2{1120.0f, 680.0f};
    desc.min_size = Vec2{540.0f, 440.0f};
    desc.resizable = true;

    st.window = st.app->create_window(desc);
    if (!st.window) return 1;
    st.app->set_theme(Theme::dark());

    std::vector<NavigationViewItem> nav_items;
    nav_items.push_back(NavigationViewItem("processes", "进程 / Processes", NavigationIcon::Collections));
    nav_items.push_back(NavigationViewItem("performance", "性能 / Performance", NavigationIcon::Progress));
    nav_items.push_back(NavigationViewItem("details", "详细信息 / Details", NavigationIcon::Layout));
    nav_items.push_back(NavigationViewItem("connections", "连接 / Connections", NavigationIcon::Sparkles));

    auto nav = NavigationView()
        .menu_items(std::move(nav_items))
        .selected_id(st.nav_selected)
        .pane_display_mode(NavigationPaneDisplayMode::LeftCompact)
        .open_pane_length(180.0f)
        .is_back_button_visible(false)
        .is_settings_visible(true)
        .settings_label("设置 / Settings")
        .page_builder([&st](const std::string& id) -> WidgetPtr {
            if (id == "performance") return build_performance_view(st);
            if (id == "details") return build_details_view(st);
            if (id == "connections") return build_connections_view(st);
            if (id == "__settings__") return build_settings_view(st);
            return build_processes_view(st);
        });

    auto root = VStack {
        // Top Search & Title Bar
        Box {
            HStack {
                Text(std::string("KTaskManager v") + KTM_APP_VERSION)
                    .font_size(13.5f)
                    .font_weight(FontWeight::SemiBold),
                Spacer(),
                Box {
                    TextBox()
                        .placeholder("Search process, PID, or port...")
                        .on_change([&st](const std::string& s) { st.search_query.set(s); })
                }.width(300.0f),
                Spacer(),
                Button("中 / EN")
                    .variant(ButtonVariant::Subtle)
                    .size(ButtonSize::Compact)
                    .on_click([&st]() { st.is_zh.set(!st.is_zh.get()); })
            }.spacing(10.0f).align_items(AlignItems::Center)
        }.padding(EdgeInsets(6.0f, 12.0f, 6.0f, 12.0f)),
        Expanded { std::move(nav) }
    }.align_items(AlignItems::Stretch);

    st.window->set_content(std::move(root));
    st.window->show();

#if defined(__EMSCRIPTEN__)
    emscripten_set_interval([](void*) {
        if (g_demo) g_demo->tick();
    }, 1000, nullptr);
#endif

    return st.app->run();
}
