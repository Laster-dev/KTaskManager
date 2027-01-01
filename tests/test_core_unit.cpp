#include "test_harness.hpp"

#include "ktm/app_history_collector.hpp"
#include "ktm/config.hpp"
#include "ktm/cli_options.hpp"
#include "ktm/controllers.hpp"
#include "ktm/models.hpp"
#include "ktm/performance_collector.hpp"
#include "ktm/process_collector.hpp"
#include "ktm/proxy_topology.hpp"
#include "ktm/query.hpp"
#include "ktm/signature_cache.hpp"
#include "ktm/types.hpp"
#include "ktm/updater.hpp"
#include "ktm/wsl_manager.hpp"

#include <Windows.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <thread>

using namespace ktm;

namespace ktm {
struct WslManagerTestAccess {
    static std::wstring launch_args(const std::wstring& path) {
        return WslManager::agent_launch_args(path, L"v2_test");
    }
    static std::mutex& connection_mutex(WslManager& manager) { return manager.mu_; }
};
} // namespace ktm

static void test_wsl_agent_arguments() {
    const std::wstring path = L"/mnt/c/Temp dir/$USER's 文件/agent.gz";
    const auto cmd = L"wsl.exe " + WslManagerTestAccess::launch_args(path);
    int argc = 0;
    auto argv = ::CommandLineToArgvW(cmd.c_str(), &argc);
    KTM_EXPECT_TRUE(argv != nullptr);
    if (!argv) return;
    KTM_EXPECT_EQ(argc, 10);
    if (argc == 10) {
        KTM_EXPECT_EQ(std::wstring(argv[4]), L"--exec");
        KTM_EXPECT_EQ(std::wstring(argv[5]), L"sh");
        KTM_EXPECT_EQ(std::wstring(argv[6]), L"-c");
        const std::wstring script = argv[7];
        KTM_EXPECT_NE(script.find(L"gzip -dc \"$1\""), std::wstring::npos);
        KTM_EXPECT_EQ(script.find(path), std::wstring::npos);
        KTM_EXPECT_EQ(std::wstring(argv[8]), L"_");
        KTM_EXPECT_EQ(std::wstring(argv[9]), path);
    }
    ::LocalFree(argv);
}

static void test_wsl_busy_disconnect() {
    WslManager manager;
    // Simulate a worker deploying the agent while the UI refreshes another page.
    std::unique_lock<std::mutex> busy(WslManagerTestAccess::connection_mutex(manager));
    bool disconnected = true;
    std::thread refresh([&] { disconnected = manager.try_disconnect(); });
    const auto result = ::WaitForSingleObject(refresh.native_handle(), 2000);
    busy.unlock();
    refresh.join();
    KTM_EXPECT_EQ(result, WAIT_OBJECT_0);
    KTM_EXPECT_FALSE(disconnected);
    KTM_EXPECT_TRUE(manager.try_disconnect());
}

static void test_ring_buffer() {
    RingBuffer<float, 4> rb;
    KTM_EXPECT_TRUE(rb.empty());
    KTM_EXPECT_EQ(rb.size(), 0u);

    rb.push(10.0f);
    rb.push(20.0f);
    KTM_EXPECT_EQ(rb.size(), 2u);
    KTM_EXPECT_NEAR(rb[0], 10.0f, 1e-5);
    KTM_EXPECT_NEAR(rb[1], 20.0f, 1e-5);
    KTM_EXPECT_NEAR(rb.latest(), 20.0f, 1e-5);

    rb.push(30.0f);
    rb.push(40.0f);
    rb.push(50.0f); // Overwrites 10.0f
    KTM_EXPECT_EQ(rb.size(), 4u);
    auto vec = rb.to_vector();
    KTM_EXPECT_EQ(vec.size(), 4u);
    KTM_EXPECT_NEAR(vec[0], 20.0f, 1e-5);
    KTM_EXPECT_NEAR(vec[1], 30.0f, 1e-5);
    KTM_EXPECT_NEAR(vec[2], 40.0f, 1e-5);
    KTM_EXPECT_NEAR(vec[3], 50.0f, 1e-5);
    KTM_EXPECT_NEAR(rb.latest(), 50.0f, 1e-5);

    rb.clear();
    KTM_EXPECT_TRUE(rb.empty());

    // SharedRingBuffer: lazy growth, COW snapshot isolation, chunk eviction, last_n
    SharedRingBuffer<float, 5, 2> srb;
    KTM_EXPECT_TRUE(srb.empty());
    KTM_EXPECT_EQ(srb.size(), 0u);
    KTM_EXPECT_NEAR(srb.latest(), 0.0f, 1e-5);

    for (int i = 1; i <= 5; ++i) srb.push(static_cast<float>(i * 10));
    KTM_EXPECT_EQ(srb.size(), 5u);
    KTM_EXPECT_NEAR(srb[0], 10.0f, 1e-5);
    KTM_EXPECT_NEAR(srb.latest(), 50.0f, 1e-5);

    // Snapshot copy shares chunks; subsequent pushes must NOT mutate snapshot
    const auto snap = srb;
    srb.push(60.0f);
    srb.push(70.0f); // Triggers head chunk eviction (head_offset reaches ChunkSize=2)
    srb.push(80.0f);
    KTM_EXPECT_EQ(srb.size(), 5u);
    auto svec = srb.to_vector();
    KTM_EXPECT_EQ(svec.size(), 5u);
    KTM_EXPECT_NEAR(svec[0], 40.0f, 1e-5);
    KTM_EXPECT_NEAR(svec[4], 80.0f, 1e-5);
    auto last3 = srb.last_n(3);
    KTM_EXPECT_EQ(last3.size(), 3u);
    KTM_EXPECT_NEAR(last3[0], 60.0f, 1e-5);
    KTM_EXPECT_NEAR(last3[2], 80.0f, 1e-5);

    // Verify COW snapshot remained intact
    KTM_EXPECT_EQ(snap.size(), 5u);
    KTM_EXPECT_NEAR(snap[0], 10.0f, 1e-5);
    KTM_EXPECT_NEAR(snap[4], 50.0f, 1e-5);

    srb.clear();
    KTM_EXPECT_TRUE(srb.empty());
}

static void test_cpu_percent_formula() {
    // 0 wall time -> 0%
    KTM_EXPECT_NEAR(ProcessCollector::compute_cpu_percent(1000, 0, 8), 0.0, 1e-6);
    // 0 cores -> 0%
    KTM_EXPECT_NEAR(ProcessCollector::compute_cpu_percent(1000, 1000, 0), 0.0, 1e-6);
    // 1 core 100% busy on an 8-core machine -> 12.5%
    KTM_EXPECT_NEAR(ProcessCollector::compute_cpu_percent(10'000'000ULL, 10'000'000ULL, 8), 12.5, 1e-5);
    // Over-100% clamped to 100.0
    KTM_EXPECT_NEAR(ProcessCollector::compute_cpu_percent(100'000'000ULL, 10'000'000ULL, 4), 100.0, 1e-5);

    // CycleTime proportion formula
    KTM_EXPECT_NEAR(ProcessCollector::compute_cycle_cpu_percent(500, 0), 0.0, 1e-6);
    KTM_EXPECT_NEAR(ProcessCollector::compute_cycle_cpu_percent(0, 1000), 0.0, 1e-6);
    KTM_EXPECT_NEAR(ProcessCollector::compute_cycle_cpu_percent(250, 1000), 25.0, 1e-5);
    KTM_EXPECT_NEAR(ProcessCollector::compute_cycle_cpu_percent(1500, 1000), 100.0, 1e-5);
}

static void test_process_grouping() {
    std::vector<ProcessInfo> procs;

    ProcessInfo idle;
    idle.pid = 0;
    idle.name = "System Idle Process";
    idle.category = ProcessCategory::Windows;
    procs.push_back(idle);

    ProcessInfo chrome_bg;
    chrome_bg.pid = 100;
    chrome_bg.parent_pid = 101;
    chrome_bg.name = "chrome.exe";
    chrome_bg.display_name = "Google Chrome";
    chrome_bg.category = ProcessCategory::Background;
    chrome_bg.cpu_percent = 4.5;
    chrome_bg.private_working_set_bytes = 100 * 1024 * 1024ULL;
    procs.push_back(chrome_bg);

    ProcessInfo chrome_ui;
    chrome_ui.pid = 101;
    chrome_ui.name = "chrome.exe";
    chrome_ui.display_name = "Google Chrome";
    chrome_ui.category = ProcessCategory::App;
    chrome_ui.has_visible_window = true;
    chrome_ui.cpu_percent = 5.5;
    chrome_ui.private_working_set_bytes = 200 * 1024 * 1024ULL;
    chrome_ui.is_efficiency_mode = true;
    procs.push_back(chrome_ui);

    ProcessInfo standalone_worker;
    standalone_worker.pid = 102;
    standalone_worker.parent_pid = 999;
    standalone_worker.name = "chrome.exe";
    standalone_worker.display_name = "Google Chrome";
    standalone_worker.category = ProcessCategory::Background;
    standalone_worker.cpu_percent = 1.0;
    procs.push_back(standalone_worker);

    ProcessInfo svchost;
    svchost.pid = 200;
    svchost.name = "svchost.exe";
    svchost.display_name = "Host Process for Windows Services";
    svchost.category = ProcessCategory::Windows;
    svchost.cpu_percent = 1.0;
    svchost.private_working_set_bytes = 20 * 1024 * 1024ULL;
    procs.push_back(svchost);

    auto groups = ProcessCollector::build_process_groups(procs);
    // PID 0 excluded, chrome_bg + chrome_ui merged by process tree, standalone_worker + svchost separate -> 3 groups
    KTM_EXPECT_EQ(groups.size(), 3u);

    const ProcessGroup* chrome_grp = nullptr;
    const ProcessGroup* worker_grp = nullptr;
    for (const auto& g : groups) {
        if (g.group_key == "tree:101") chrome_grp = &g;
        if (g.group_key == "tree:102") worker_grp = &g;
    }
    KTM_EXPECT_TRUE(chrome_grp != nullptr);
    KTM_EXPECT_TRUE(worker_grp != nullptr);
    if (chrome_grp) {
        KTM_EXPECT_EQ(chrome_grp->category, ProcessCategory::App);
        KTM_EXPECT_EQ(chrome_grp->primary_pid, 101u);
        KTM_EXPECT_EQ(chrome_grp->child_pids.size(), 2u);
        KTM_EXPECT_NEAR(chrome_grp->cpu_percent, 10.0, 1e-5);
        KTM_EXPECT_EQ(chrome_grp->memory_bytes, 300 * 1024 * 1024ULL);
        KTM_EXPECT_TRUE(chrome_grp->any_efficiency_mode);
    }
    if (worker_grp) {
        KTM_EXPECT_EQ(worker_grp->category, ProcessCategory::Background);
        KTM_EXPECT_EQ(worker_grp->child_pids.size(), 1u);
    }

    // 1. Single-app UWP package merges companion RuntimeBroker + backgroundTaskHost (e.g. Microsoft Store Server (3)),
    //    and non-packaged desktop child (powershell.exe) is NOT absorbed into a packaged parent (WindowsTerminal.exe).
    std::vector<ProcessInfo> pkg_procs;
    ProcessInfo broker;
    broker.pid = 303;
    broker.name = "RuntimeBroker.exe";
    broker.display_name = "Runtime Broker";
    broker.package_full_name = "Microsoft.WindowsStore_2261.0_x64__8wekyb3d8bbwe";
    broker.aumid = "Microsoft.WindowsStore_8wekyb3d8bbwe!RuntimeBroker";
    broker.category = ProcessCategory::Background;
    broker.cpu_percent = 0.5;
    pkg_procs.push_back(broker);

    ProcessInfo bg_host;
    bg_host.pid = 302;
    bg_host.name = "backgroundTaskHost.exe";
    bg_host.display_name = "Microsoft Store";
    bg_host.package_full_name = "Microsoft.WindowsStore_2261.0_x64__8wekyb3d8bbwe";
    bg_host.aumid = "Microsoft.WindowsStore_8wekyb3d8bbwe!App";
    bg_host.category = ProcessCategory::Background;
    bg_host.cpu_percent = 1.0;
    pkg_procs.push_back(bg_host);

    ProcessInfo store_srv;
    store_srv.pid = 301;
    store_srv.name = "StoreDesktopExtension.exe";
    store_srv.display_name = "Microsoft Store Server";
    store_srv.package_full_name = "Microsoft.WindowsStore_2261.0_x64__8wekyb3d8bbwe";
    store_srv.aumid = "Microsoft.WindowsStore_8wekyb3d8bbwe!App";
    store_srv.category = ProcessCategory::Background;
    store_srv.cpu_percent = 2.0;
    store_srv.private_working_set_bytes = 50 * 1024 * 1024ULL;
    pkg_procs.push_back(store_srv);

    ProcessInfo wt;
    wt.pid = 401;
    wt.name = "WindowsTerminal.exe";
    wt.display_name = "终端";
    wt.package_full_name = "Microsoft.WindowsTerminal_1.22_x64__8wekyb3d8bbwe";
    wt.aumid = "Microsoft.WindowsTerminal_8wekyb3d8bbwe!App";
    wt.category = ProcessCategory::App;
    wt.has_visible_window = true;
    pkg_procs.push_back(wt);

    ProcessInfo ps;
    ps.pid = 402;
    ps.parent_pid = 401; // Spawned by WindowsTerminal, but NOT packaged
    ps.name = "powershell.exe";
    ps.display_name = "Windows PowerShell 5.1";
    ps.category = ProcessCategory::Background;
    pkg_procs.push_back(ps);

    // 2. Session 0 OS service tree (SearchIndexer + SearchFilterHost) merges into 1 group.
    ProcessInfo indexer;
    indexer.pid = 501;
    indexer.parent_pid = 10; // services.exe (not in list)
    indexer.session_id = 0;
    indexer.name = "SearchIndexer.exe";
    indexer.display_name = "Microsoft Windows Search 索引器";
    indexer.is_windows_os_binary = true;
    indexer.category = ProcessCategory::Background;
    pkg_procs.push_back(indexer);

    ProcessInfo filter_host;
    filter_host.pid = 502;
    filter_host.parent_pid = 501;
    filter_host.session_id = 0;
    filter_host.name = "SearchFilterHost.exe";
    filter_host.display_name = "Microsoft Windows Search Filter Host";
    filter_host.is_windows_os_binary = true;
    filter_host.category = ProcessCategory::Background;
    pkg_procs.push_back(filter_host);

    // 3. Desktop parent (Code.exe, visible window):
    //    - same-exe child (Code.exe) merges;
    //    - different-exe windowless child (node.exe) merges (0x180042E1B checks child windows);
    //    - different-exe GUI child with visible window (calc_gui.exe) does NOT merge.
    ProcessInfo code_main;
    code_main.pid = 601;
    code_main.create_time_100ns = 1000;
    code_main.name = "Code.exe";
    code_main.display_name = "Visual Studio Code";
    code_main.has_visible_window = true;
    code_main.category = ProcessCategory::App;
    pkg_procs.push_back(code_main);

    ProcessInfo code_worker;
    code_worker.pid = 602;
    code_worker.parent_pid = 601;
    code_worker.create_time_100ns = 2000;
    code_worker.name = "Code.exe";
    code_worker.display_name = "Visual Studio Code";
    code_worker.status = ProcessStatus::Suspended; // Only 1 child suspended -> group must NOT be Suspended
    code_worker.category = ProcessCategory::Background;
    pkg_procs.push_back(code_worker);

    ProcessInfo node_child;
    node_child.pid = 603;
    node_child.parent_pid = 601;
    node_child.create_time_100ns = 3000;
    node_child.name = "node.exe";
    node_child.display_name = "Node.js";
    node_child.category = ProcessCategory::Background;
    pkg_procs.push_back(node_child);

    ProcessInfo packaged_child;
    packaged_child.pid = 605;
    packaged_child.parent_pid = 603; // Spawned by desktop child, but packaged (Type 3) -> stays in own package group
    packaged_child.create_time_100ns = 3500;
    packaged_child.name = "extension-host.exe";
    packaged_child.display_name = "ChatGPT";
    packaged_child.package_full_name = "OpenAI.Codex_1.0_x64__2p2nqsd0c76g0";
    packaged_child.category = ProcessCategory::Background;
    pkg_procs.push_back(packaged_child);

    ProcessInfo gui_child;
    gui_child.pid = 604;
    gui_child.parent_pid = 601;
    gui_child.create_time_100ns = 4000;
    gui_child.name = "other_gui.exe";
    gui_child.display_name = "Other GUI";
    gui_child.has_visible_window = true;
    gui_child.category = ProcessCategory::App;
    pkg_procs.push_back(gui_child);

    // 4. Notepad.exe is explicitly excluded from packaged grouping (sub_1800436E4).
    ProcessInfo np1;
    np1.pid = 701;
    np1.name = "Notepad.exe";
    np1.package_full_name = "Microsoft.WindowsNotepad_11.0_x64__8wekyb3d8bbwe";
    np1.category = ProcessCategory::App;
    np1.has_visible_window = true;
    pkg_procs.push_back(np1);

    ProcessInfo np2;
    np2.pid = 702;
    np2.name = "Notepad.exe";
    np2.package_full_name = "Microsoft.WindowsNotepad_11.0_x64__8wekyb3d8bbwe";
    np2.category = ProcessCategory::App;
    np2.has_visible_window = true;
    pkg_procs.push_back(np2);

    auto pkg_groups = ProcessCollector::build_process_groups(pkg_procs);
    // Expected: Store (3), WindowsTerminal (1), powershell (1), SearchIndexer (2),
    //           Code (3: main+worker+node), Codex pkg (1), other_gui (1), Notepad 701 (1), Notepad 702 (1) = 9 groups
    KTM_EXPECT_EQ(pkg_groups.size(), 9u);
    ProcessCollector::append_system_pseudo_groups(pkg_groups, 1.25);
    KTM_EXPECT_EQ(pkg_groups.size(), 11u);

    const ProcessGroup* store_grp = nullptr;
    const ProcessGroup* wt_grp = nullptr;
    const ProcessGroup* ps_grp = nullptr;
    const ProcessGroup* search_grp = nullptr;
    const ProcessGroup* code_grp = nullptr;
    const ProcessGroup* codex_grp = nullptr;
    const ProcessGroup* gui_grp = nullptr;
    const ProcessGroup* irq_grp = nullptr;
    const ProcessGroup* tmp_grp = nullptr;
    for (const auto& g : pkg_groups) {
        if (g.group_key == "pfn:microsoft.windowsstore_8wekyb3d8bbwe") store_grp = &g;
        if (g.group_key == "pfn:microsoft.windowsterminal_8wekyb3d8bbwe") wt_grp = &g;
        if (g.group_key == "tree:402") ps_grp = &g;
        if (g.group_key == "tree:501") search_grp = &g;
        if (g.group_key == "tree:601") code_grp = &g;
        if (g.group_key == "pfn:openai.codex_2p2nqsd0c76g0") codex_grp = &g;
        if (g.group_key == "tree:604") gui_grp = &g;
        if (g.group_key == "fake:1") irq_grp = &g;
        if (g.group_key == "fake:-2") tmp_grp = &g;
    }
    KTM_EXPECT_TRUE(code_grp != nullptr);
    if (code_grp) {
        KTM_EXPECT_EQ(code_grp->child_pids.size(), 3u);
        KTM_EXPECT_EQ(code_grp->category, ProcessCategory::App);
        KTM_EXPECT_FALSE(code_grp->any_suspended);
    }
    KTM_EXPECT_TRUE(codex_grp != nullptr);
    if (codex_grp) {
        KTM_EXPECT_EQ(codex_grp->child_pids.size(), 1u);
        KTM_EXPECT_EQ(codex_grp->primary_pid, 605u);
    }
    KTM_EXPECT_TRUE(gui_grp != nullptr);
    if (gui_grp) {
        KTM_EXPECT_EQ(gui_grp->child_pids.size(), 1u);
        KTM_EXPECT_EQ(gui_grp->category, ProcessCategory::App);
    }
    KTM_EXPECT_TRUE(store_grp != nullptr);
    if (store_grp) {
        KTM_EXPECT_EQ(store_grp->child_pids.size(), 3u);
        KTM_EXPECT_EQ(store_grp->primary_pid, 301u); // StoreDesktopExtension promoted over RuntimeBroker/bgHost
        KTM_EXPECT_EQ(store_grp->name, "Microsoft Store Server");
        KTM_EXPECT_NEAR(store_grp->cpu_percent, 3.5, 1e-5);
    }
    KTM_EXPECT_TRUE(wt_grp != nullptr);
    if (wt_grp) {
        KTM_EXPECT_EQ(wt_grp->child_pids.size(), 1u); // powershell NOT absorbed
    }
    KTM_EXPECT_TRUE(ps_grp != nullptr);
    if (ps_grp) {
        KTM_EXPECT_EQ(ps_grp->category, ProcessCategory::Background);
        KTM_EXPECT_EQ(ps_grp->child_pids.size(), 1u);
    }
    KTM_EXPECT_TRUE(search_grp != nullptr);
    if (search_grp) {
        KTM_EXPECT_EQ(search_grp->child_pids.size(), 2u);
        KTM_EXPECT_EQ(search_grp->primary_pid, 501u);
    }
    KTM_EXPECT_TRUE(irq_grp != nullptr);
    if (irq_grp) {
        KTM_EXPECT_NEAR(irq_grp->cpu_percent, 1.25, 1e-5);
    }
    KTM_EXPECT_TRUE(tmp_grp != nullptr);
    if (tmp_grp) {
        KTM_EXPECT_NEAR(tmp_grp->cpu_percent, 0.0, 1e-6);
    }
}

static void test_power_trend_and_gpu_engine_aggregation() {
    KTM_EXPECT_NEAR(ProcessCollector::estimate_power_score(10.0, 5.0, 0.0), 14.0, 1e-6);
    KTM_EXPECT_NEAR(ProcessCollector::estimate_power_score(0.0, 0.0, 10.0 * 1024.0 * 1024.0), 1.5, 1e-6);

    ProcessCollector collector;
    std::vector<ProcessInfo> procs(1);
    procs[0].pid = 4242;
    procs[0].create_time_100ns = 1234;
    procs[0].cpu_percent = 5.0;
    collector.update_power_trends(procs);
    KTM_EXPECT_EQ(procs[0].power_usage_trend, PowerUsageTrend::Stable);
    KTM_EXPECT_EQ(procs[0].power_usage, PowerUsageLevel::Moderate);

    procs[0].cpu_percent = 60.0;
    collector.update_power_trends(procs);
    KTM_EXPECT_EQ(procs[0].power_usage_trend, PowerUsageTrend::Rising);
    KTM_EXPECT_EQ(procs[0].power_usage, PowerUsageLevel::VeryHigh);

    procs[0].cpu_percent = 0.0;
    collector.update_power_trends(procs);
    KTM_EXPECT_EQ(procs[0].power_usage_trend, PowerUsageTrend::Falling);
    KTM_EXPECT_EQ(procs[0].power_usage, PowerUsageLevel::VeryLow);

    for (int i = 0; i < 30; ++i) {
        collector.update_power_trends(procs);
    }
    KTM_EXPECT_EQ(procs[0].power_usage_trend, PowerUsageTrend::Stable);

    std::vector<ProcessInfo> members;
    ProcessInfo parent;
    parent.pid = 500;
    parent.name = "app.exe";
    parent.display_name = "App";
    parent.create_time_100ns = 100;
    parent.cpu_percent = 2.0;
    parent.gpu_percent = 4.0;
    parent.gpu_engine = "GPU 0 - 3D";
    parent.power_usage_trend = PowerUsageTrend::Stable;
    members.push_back(parent);

    ProcessInfo child;
    child.pid = 501;
    child.parent_pid = 500;
    child.name = "app.exe";
    child.display_name = "App";
    child.create_time_100ns = 200;
    child.cpu_percent = 80.0;
    child.gpu_percent = 35.0;
    child.gpu_engine = "GPU 0 - Video Decode";
    child.power_usage_trend = PowerUsageTrend::Rising;
    members.push_back(child);

    auto groups = ProcessCollector::build_process_groups(members);
    const ProcessGroup* grp = nullptr;
    for (const auto& g : groups) {
        if (g.child_pids.size() == 2) grp = &g;
    }
    KTM_EXPECT_TRUE(grp != nullptr);
    if (grp) {
        KTM_EXPECT_TRUE(grp->gpu_engine == "GPU 0 - Video Decode");
        KTM_EXPECT_EQ(grp->power_usage_trend, PowerUsageTrend::Rising);
    }
}

static void test_snapshot_query_sort_and_search() {
    SystemSnapshot snap;

    ProcessInfo p1;
    p1.pid = 10;
    p1.name = "Alpha.exe";
    p1.publisher = "Acme Corp";
    p1.cpu_percent = 2.0;
    p1.private_working_set_bytes = 5000;

    ProcessInfo p2;
    p2.pid = 20;
    p2.name = "Beta.exe";
    p2.publisher = "Microsoft";
    p2.cpu_percent = 15.0;
    p2.private_working_set_bytes = 1000;

    ProcessInfo p3;
    p3.pid = 30;
    p3.name = "Gamma.exe";
    p3.publisher = "Microsoft";
    p3.cpu_percent = 8.0;
    p3.private_working_set_bytes = 9000;

    snap.processes = {p1, p2, p3};

    // Sort by CPU descending
    auto by_cpu = SnapshotQuery::query_processes(snap, ProcessSortColumn::Cpu, {"", true});
    KTM_EXPECT_EQ(by_cpu.size(), 3u);
    KTM_EXPECT_EQ(by_cpu[0]->pid, 20u);
    KTM_EXPECT_EQ(by_cpu[1]->pid, 30u);
    KTM_EXPECT_EQ(by_cpu[2]->pid, 10u);

    // Sort by Memory ascending
    auto by_mem = SnapshotQuery::query_processes(snap, ProcessSortColumn::Memory, {"", false});
    KTM_EXPECT_EQ(by_mem[0]->pid, 20u);
    KTM_EXPECT_EQ(by_mem[1]->pid, 10u);
    KTM_EXPECT_EQ(by_mem[2]->pid, 30u);

    // Case-insensitive search by publisher
    auto ms = SnapshotQuery::query_processes(snap, ProcessSortColumn::Pid, {"microsoft", false});
    KTM_EXPECT_EQ(ms.size(), 2u);
    KTM_EXPECT_EQ(ms[0]->pid, 20u);
    KTM_EXPECT_EQ(ms[1]->pid, 30u);

    // Search by PID
    auto by_pid = SnapshotQuery::query_processes(snap, ProcessSortColumn::Pid, {"30", false});
    KTM_EXPECT_EQ(by_pid.size(), 1u);
    KTM_EXPECT_EQ(by_pid[0]->name, "Gamma.exe");

    // Service lookup by PID
    ServiceInfo s1;
    s1.name = "EventLog";
    s1.pid = 20;
    s1.state = ServiceState::Running;
    snap.services.push_back(s1);

    auto svcs = SnapshotQuery::find_services_by_pid(snap, 20);
    KTM_EXPECT_EQ(svcs.size(), 1u);
    KTM_EXPECT_EQ(svcs[0]->name, "EventLog");

    // ProcessGroup search: match by executable name / image_path even when group display name is localized (Issue #2)
    ProcessInfo wt_ui;
    wt_ui.pid = 4001;
    wt_ui.name = "WeTypeUI.exe";
    wt_ui.display_name = "微信输入法UI";
    wt_ui.image_path = "C:\\Program Files (x86)\\Tencent\\WeType\\WeTypeUI.exe";
    wt_ui.category = ProcessCategory::Background;

    ProcessInfo wt_eng;
    wt_eng.pid = 4002;
    wt_eng.name = "WeTypeEngine.exe";
    wt_eng.display_name = "微信输入法引擎";
    wt_eng.image_path = "C:\\Program Files (x86)\\Tencent\\WeType\\WeTypeEngine.exe";
    wt_eng.category = ProcessCategory::Background;

    snap.processes.push_back(wt_ui);
    snap.processes.push_back(wt_eng);

    ProcessGroup g_ui;
    g_ui.group_key = "微信输入法ui";
    g_ui.name = "微信输入法UI";
    g_ui.primary_pid = 4001;
    g_ui.child_pids = {4001};

    ProcessGroup g_eng;
    g_eng.group_key = "微信输入法引擎";
    g_eng.name = "微信输入法引擎";
    g_eng.primary_pid = 4002;
    g_eng.child_pids = {4002};

    snap.process_groups = {g_ui, g_eng};

    auto grp_by_exe = SnapshotQuery::query_process_groups(snap, ProcessSortColumn::Name, {"wetype", false}, false);
    KTM_EXPECT_EQ(grp_by_exe.size(), 2u);

    auto grp_by_path = SnapshotQuery::query_process_groups(snap, ProcessSortColumn::Name, {"tencent", false}, false);
    KTM_EXPECT_EQ(grp_by_path.size(), 2u);

    auto grp_by_cn = SnapshotQuery::query_process_groups(snap, ProcessSortColumn::Name, {"微信输入法", false}, false);
    KTM_EXPECT_EQ(grp_by_cn.size(), 2u);
}

static void test_app_config_roundtrip() {
    wchar_t tmp_dir[MAX_PATH]{};
    KTM_EXPECT_TRUE(::GetTempPathW(MAX_PATH, tmp_dir) > 0);
    wchar_t cfg_path_w[MAX_PATH]{};
    ::swprintf(cfg_path_w, MAX_PATH, L"%sktm_test_cfg_%lu.ini", tmp_dir, ::GetCurrentProcessId());
    char cfg_path[MAX_PATH * 2]{};
    ::WideCharToMultiByte(CP_UTF8, 0, cfg_path_w, -1, cfg_path, sizeof(cfg_path), nullptr, nullptr);

    AppConfig in;
    in.is_dark = false;
    in.backdrop_idx = 2;
    in.update_speed_idx = 0;
    in.byte_unit_idx = 1;
    in.default_page = "performance";
    in.always_on_top = true;
    in.minimize_to_tray = true;
    in.auto_elevate_on_startup = true;
    in.auto_check_updates = false;
    in.update_behavior = 2;
    in.update_mirror_mode = 3;
    in.update_mirror_custom_url = "https://my-mirror.example.com/";
    in.update_proxy_url = "http://127.0.0.1:7890";
    in.skipped_update_version = "v0.9.0";
    in.proc_view_mode = 1;
    in.hide_system_processes = true;
    in.affinity_rules["game.exe"] = 0x0FULL;
    in.affinity_rules["encoder.exe"] = 0xF0ULL;
    in.cpu_show_logical_cores = true;
    in.cpu_show_kernel_times = false;
    in.show_virtual_network_adapters = false;
    in.gpu_view_mode = 2;
    in.perf_selected = "disk:0";
    in.app_history_reset_time_ft = 134411503080080000ULL;
    in.window_width = 1420.0f;
    in.window_height = 860.0f;
    in.proc_visible_cols = {1, 1, 0, 1};
    in.proc_col_widths = {260.0f, 80.0f, 90.0f, 110.0f};
    in.proc_sort_col = 2;
    in.proc_sort_dir = 2;
    in.detail_visible_cols = {1, 0, 1};
    in.detail_col_widths = {210.0f, 75.0f, 120.0f};
    in.detail_sort_col = 1;
    in.detail_sort_dir = 1;

    KTM_EXPECT_TRUE(AppConfig::save(in, cfg_path));
    AppConfig out = AppConfig::load(cfg_path);
    ::DeleteFileW(cfg_path_w);

    KTM_EXPECT_EQ(out.is_dark, in.is_dark);
    KTM_EXPECT_EQ(out.backdrop_idx, in.backdrop_idx);
    KTM_EXPECT_EQ(out.update_speed_idx, in.update_speed_idx);
    KTM_EXPECT_EQ(out.byte_unit_idx, in.byte_unit_idx);
    KTM_EXPECT_EQ(out.default_page, in.default_page);
    KTM_EXPECT_EQ(out.always_on_top, in.always_on_top);
    KTM_EXPECT_EQ(out.minimize_to_tray, in.minimize_to_tray);
    KTM_EXPECT_EQ(out.auto_elevate_on_startup, in.auto_elevate_on_startup);
    KTM_EXPECT_EQ(out.auto_check_updates, in.auto_check_updates);
    KTM_EXPECT_EQ(out.update_behavior, in.update_behavior);
    KTM_EXPECT_EQ(out.update_mirror_mode, in.update_mirror_mode);
    KTM_EXPECT_EQ(out.update_mirror_custom_url, in.update_mirror_custom_url);
    KTM_EXPECT_EQ(out.update_proxy_url, in.update_proxy_url);
    KTM_EXPECT_EQ(out.skipped_update_version, in.skipped_update_version);
    KTM_EXPECT_EQ(out.proc_view_mode, in.proc_view_mode);
    KTM_EXPECT_EQ(out.hide_system_processes, in.hide_system_processes);
    KTM_EXPECT_EQ(out.affinity_rules.size(), 2u);
    KTM_EXPECT_EQ(out.affinity_rules["game.exe"], 0x0FULL);
    KTM_EXPECT_EQ(out.affinity_rules["encoder.exe"], 0xF0ULL);
    KTM_EXPECT_EQ(out.cpu_show_logical_cores, in.cpu_show_logical_cores);
    KTM_EXPECT_EQ(out.cpu_show_kernel_times, in.cpu_show_kernel_times);
    KTM_EXPECT_EQ(out.show_virtual_network_adapters, in.show_virtual_network_adapters);
    KTM_EXPECT_EQ(out.gpu_view_mode, in.gpu_view_mode);
    KTM_EXPECT_EQ(out.perf_selected, in.perf_selected);
    KTM_EXPECT_EQ(out.app_history_reset_time_ft, in.app_history_reset_time_ft);
    KTM_EXPECT_NEAR(out.window_width, in.window_width, 0.2f);
    KTM_EXPECT_NEAR(out.window_height, in.window_height, 0.2f);
    KTM_EXPECT_EQ(out.proc_visible_cols.size(), 4u);
    KTM_EXPECT_EQ(out.proc_col_widths.size(), 4u);
    KTM_EXPECT_EQ(out.proc_sort_col, 2);
    KTM_EXPECT_EQ(out.proc_sort_dir, 2);
    KTM_EXPECT_EQ(out.detail_visible_cols.size(), 3u);
    KTM_EXPECT_EQ(out.detail_sort_col, 1);
}

static void test_app_history_and_uac_api() {
    AppHistoryCollector collector;
    ProcessInfo desktop_p;
    desktop_p.pid = 5001;
    desktop_p.name = "notepad.exe";
    desktop_p.display_name = "记事本";
    desktop_p.cpu_time_100ns = 5000000ULL;

    ProcessInfo pkg_p;
    pkg_p.pid = 5002;
    pkg_p.name = "CalculatorApp.exe";
    pkg_p.display_name = "计算器";
    pkg_p.package_full_name = "Microsoft.WindowsCalculator_11.0_x64__8wekyb3d8bbwe";
    pkg_p.cpu_time_100ns = 9000000ULL;

    std::vector<AppHistoryEntry> entries;
    collector.collect({desktop_p, pkg_p}, 1.0, entries);
    // Simulate a second tick (+500ms CPU delta) so both SRUM-seeded and live-only modes accumulate delta
    desktop_p.cpu_time_100ns += 5000000ULL;
    pkg_p.cpu_time_100ns += 5000000ULL;
    collector.collect({desktop_p, pkg_p}, 1.0, entries);

    bool found_desktop = false;
    bool found_pkg = false;
    for (const auto& e : entries) {
        if (e.package_family_name == "win32:notepad.exe") {
            found_desktop = true;
            KTM_EXPECT_TRUE(!e.is_packaged);
            KTM_EXPECT_GE(e.cpu_time_ms, 500ULL);
        }
        if (e.package_family_name == "Microsoft.WindowsCalculator") {
            found_pkg = true;
            KTM_EXPECT_TRUE(e.is_packaged);
        }
    }
    KTM_EXPECT_TRUE(found_desktop);
    KTM_EXPECT_TRUE(found_pkg);

    collector.reset_history();
    KTM_EXPECT_TRUE(collector.reset_time_ft() > 0ULL);
    collector.collect({desktop_p, pkg_p}, 1.0, entries);
    for (const auto& e : entries) {
        if (e.package_family_name == "Microsoft.WindowsCalculator") {
            KTM_EXPECT_EQ(e.cpu_time_ms, 0ULL);
        }
    }
    // Calling set_uac_virtualization on invalid PID 0 returns a clean non-crash error Status
    Status uac_st = ProcessController::set_uac_virtualization(0, true);
    KTM_EXPECT_TRUE(!uac_st.ok());
}

static void test_updater_semver_proxy_and_sha256() {
    // SemVer parsing and comparison
    KTM_EXPECT_TRUE(Updater::is_newer_version("v0.2.0", "0.1.0"));
    KTM_EXPECT_TRUE(Updater::is_newer_version("v1.0.0", "v0.9.9"));
    KTM_EXPECT_TRUE(Updater::is_newer_version("0.2.0", "0.2.0-beta.1"));
    KTM_EXPECT_TRUE(!Updater::is_newer_version("0.1.0", "v0.1.0"));
    KTM_EXPECT_TRUE(!Updater::is_newer_version("0.0.9", "0.1.0"));
    KTM_EXPECT_TRUE(!Updater::is_newer_version("latest", "0.1.0"));

    // Mirror URL normalization & idempotence
    const std::string raw_url = "https://github.com/Laster-dev/KTaskManager/releases/download/v0.2.0/KTaskManager-windows-x64.exe";
    UpdateProxyConfig direct_cfg{};
    direct_cfg.mirror_mode = UpdateMirrorMode::Direct;
    KTM_EXPECT_EQ(Updater::apply_mirror_url(raw_url, direct_cfg), raw_url);

    UpdateProxyConfig ghproxy_cfg{};
    ghproxy_cfg.mirror_mode = UpdateMirrorMode::GhProxy;
    const std::string mirrored = Updater::apply_mirror_url(raw_url, ghproxy_cfg);
    KTM_EXPECT_EQ(mirrored, "https://gh-proxy.org/" + raw_url);
    KTM_EXPECT_EQ(Updater::apply_mirror_url(mirrored, ghproxy_cfg), mirrored);

    UpdateProxyConfig custom_cfg{};
    custom_cfg.mirror_mode = UpdateMirrorMode::Custom;
    custom_cfg.custom_mirror_url = "mirror.example.org/gh";
    KTM_EXPECT_EQ(Updater::apply_mirror_url(raw_url, custom_cfg),
                  "https://mirror.example.org/gh/" + raw_url);

    // SHA256SUMS.txt parsing
    const std::string sums =
        "6b7a32d251f5f898508bdc8a93e70bf578d15891f329478144e50a5d1bd71450  KTaskManager-windows-x64.exe\r\n"
        "5ea1cf58e7c1dfe4231e1bab4ab871b557b5400c4276f3b29bfb4b55e12ce1bb *SHA256SUMS.txt\n";
    KTM_EXPECT_EQ(Updater::parse_sha256_from_sums(sums, "KTaskManager-windows-x64.exe"),
                  std::string("6b7a32d251f5f898508bdc8a93e70bf578d15891f329478144e50a5d1bd71450"));
    KTM_EXPECT_EQ(Updater::parse_sha256_from_sums(sums, "sha256sums.txt"),
                  std::string("5ea1cf58e7c1dfe4231e1bab4ab871b557b5400c4276f3b29bfb4b55e12ce1bb"));
    KTM_EXPECT_EQ(Updater::parse_sha256_from_sums(sums, "other.exe"), std::string(""));

    // Atom feed release notes fallback parsing (used when api.github.com hits 403 rate limit)
    const std::string atom_sample =
        "<feed>"
        "<entry>"
        "<id>tag:github.com,2008:Repository/1/v0.6.6</id>"
        "<link rel=\"alternate\" type=\"text/html\" href=\"https://github.com/Laster-dev/KTaskManager/releases/tag/v0.6.6\"/>"
        "<title>v0.6.6</title>"
        "<content type=\"html\">&lt;p&gt;KTaskManager v0.6.6 Notes&lt;/p&gt;"
        "&lt;ol&gt;&lt;li&gt;&lt;p&gt;DX11 default ON&lt;br&gt;Native Mica &amp;amp; Acrylic&lt;/p&gt;&lt;/li&gt;"
        "&lt;li&gt;&lt;p&gt;Fixed &lt;a href=\"#\"&gt;#9&lt;/a&gt;&lt;/p&gt;&lt;/li&gt;&lt;/ol&gt;</content>"
        "</entry>"
        "</feed>";
    const std::string parsed_notes = Updater::extract_release_notes_from_atom(atom_sample, "v0.6.6");
    KTM_EXPECT_TRUE(parsed_notes.find("KTaskManager v0.6.6 Notes") != std::string::npos);
    KTM_EXPECT_TRUE(parsed_notes.find("1. DX11 default ON") != std::string::npos);
    KTM_EXPECT_TRUE(parsed_notes.find("Native Mica & Acrylic") != std::string::npos);
    KTM_EXPECT_TRUE(parsed_notes.find("2. Fixed #9") != std::string::npos);
    KTM_EXPECT_TRUE(parsed_notes.find("<p>") == std::string::npos);
    KTM_EXPECT_EQ(Updater::extract_release_notes_from_atom(atom_sample, "v9.9.9"), std::string(""));
    const std::string wrong =
        R"(<entry><link href="/releases/tag/v1.2.10"/><content>ten /releases/tag/v1.2.1</content></entry>)"
        R"(<entry><link href='/releases/tag/v1.2.1-rc.1'/><content>rc</content></entry>)";
    const std::string right = R"(<entry><link href="/releases/tag/v1.2.1"/><content>one</content></entry>)";
    KTM_EXPECT_TRUE(Updater::extract_release_notes_from_atom(wrong, "v1.2.1").empty());
    KTM_EXPECT_EQ(Updater::extract_release_notes_from_atom(wrong + right, "v1.2.1"), "one");
    const std::string after =
        R"(<entry><content>after</content><link rel="alternate" href = '/releases/tag/v1.2.1?source=test'/></entry>)";
    const std::string spaced =
        "<entry><link data-href='/releases/tag/v1.2.10' href\n =\t\"/releases/tag/v1.2.1/\"/><content>ok</content></entry>";
    const std::string misleading =
        R"(<entry><title>v1.2.1</title><content><link href='/releases/tag/v1.2.1'/></content>)"
        R"(<link href = "/releases/tag/v1.2.10"/></entry>)";
    KTM_EXPECT_EQ(Updater::extract_release_notes_from_atom(after, "v1.2.1"), "after");
    KTM_EXPECT_EQ(Updater::extract_release_notes_from_atom(spaced, "v1.2.1"), "ok");
    KTM_EXPECT_TRUE(Updater::extract_release_notes_from_atom(misleading, "v1.2.1").empty());
    KTM_EXPECT_FALSE(Updater::is_newer_version(std::string("v") + KTM_APP_VERSION, Updater::current_version()));
}

static void test_network_interface_filtering() {
    using In = PerformanceCollector::NetworkInterfaceFilterInput;

    // 1. Physical Ethernet NIC bound to Hyper-V External Switch (TCP/IP unbound -> not in IP table, Up)
    {
        In in{};
        in.hardware_interface = true;
        in.if_type = IF_TYPE_ETHERNET_CSMACD;
        in.oper_status = IfOperStatusUp;
        in.ip_table_available = true;
        in.in_ip_table = false;
        KTM_EXPECT_TRUE(PerformanceCollector::should_include_network_interface(in));
    }

    // 2. Physical Wi-Fi NIC bridged without TCP/IP (not in IP table, Up)
    {
        In in{};
        in.hardware_interface = true;
        in.if_type = IF_TYPE_IEEE80211;
        in.oper_status = IfOperStatusUp;
        in.ip_table_available = true;
        in.in_ip_table = false;
        KTM_EXPECT_TRUE(PerformanceCollector::should_include_network_interface(in));
    }

    // 3. Unbound physical Ethernet NIC that is Down/disconnected -> excluded
    {
        In in{};
        in.hardware_interface = true;
        in.if_type = IF_TYPE_ETHERNET_CSMACD;
        in.oper_status = IfOperStatusDown;
        in.ip_table_available = true;
        in.in_ip_table = false;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(in));
    }

    // 4. Hyper-V vEthernet (External/Default/WSL): software virtual NIC, Up, in IP table -> included
    {
        In in{};
        in.hardware_interface = false;
        in.endpoint_interface = false;
        in.if_type = IF_TYPE_ETHERNET_CSMACD;
        in.oper_status = IfOperStatusUp;
        in.ip_table_available = true;
        in.in_ip_table = true;
        KTM_EXPECT_TRUE(PerformanceCollector::should_include_network_interface(in));
    }

    // 5. Hyper-V vSwitch extension adapter: software virtual NIC, Up, NOT in IP table -> excluded
    {
        In in{};
        in.hardware_interface = false;
        in.endpoint_interface = false;
        in.if_type = IF_TYPE_ETHERNET_CSMACD;
        in.oper_status = IfOperStatusUp;
        in.ip_table_available = true;
        in.in_ip_table = false;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(in));
    }

    // 6. Disconnected physical NIC with IP binding (e.g. unplugged Ethernet / Wi-Fi) -> included
    {
        In in{};
        in.hardware_interface = true;
        in.if_type = IF_TYPE_IEEE80211;
        in.oper_status = IfOperStatusDown;
        in.ip_table_available = true;
        in.in_ip_table = true;
        KTM_EXPECT_TRUE(PerformanceCollector::should_include_network_interface(in));
    }

    // 7. Disconnected virtual adapter (e.g. Bluetooth PAN / Wi-Fi Direct) -> excluded
    {
        In in{};
        in.hardware_interface = false;
        in.endpoint_interface = false;
        in.if_type = IF_TYPE_ETHERNET_CSMACD;
        in.oper_status = IfOperStatusDown;
        in.ip_table_available = true;
        in.in_ip_table = true;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(in));
    }

    // 8. Filter, loopback, tunnel, and NotPresent interfaces -> always excluded
    {
        In filter{};
        filter.filter_interface = true;
        filter.hardware_interface = true;
        filter.if_type = IF_TYPE_ETHERNET_CSMACD;
        filter.oper_status = IfOperStatusUp;
        filter.ip_table_available = true;
        filter.in_ip_table = true;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(filter));

        In loopback{};
        loopback.hardware_interface = false;
        loopback.if_type = IF_TYPE_SOFTWARE_LOOPBACK;
        loopback.oper_status = IfOperStatusUp;
        loopback.ip_table_available = true;
        loopback.in_ip_table = true;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(loopback));

        In tunnel{};
        tunnel.endpoint_interface = true;
        tunnel.if_type = IF_TYPE_TUNNEL;
        tunnel.oper_status = IfOperStatusUp;
        tunnel.ip_table_available = true;
        tunnel.in_ip_table = true;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(tunnel));

        In not_present{};
        not_present.hardware_interface = true;
        not_present.if_type = IF_TYPE_ETHERNET_CSMACD;
        not_present.oper_status = IfOperStatusNotPresent;
        not_present.ip_table_available = true;
        not_present.in_ip_table = true;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(not_present));
    }

    // 9. Fallback when GetAdaptersAddresses fails (ip_table_available == false)
    {
        In hw_eth{};
        hw_eth.hardware_interface = true;
        hw_eth.if_type = IF_TYPE_ETHERNET_CSMACD;
        hw_eth.oper_status = IfOperStatusUp;
        hw_eth.ip_table_available = false;
        KTM_EXPECT_TRUE(PerformanceCollector::should_include_network_interface(hw_eth));

        In sw_virt{};
        sw_virt.hardware_interface = false;
        sw_virt.endpoint_interface = false;
        sw_virt.if_type = IF_TYPE_ETHERNET_CSMACD;
        sw_virt.oper_status = IfOperStatusUp;
        sw_virt.ip_table_available = false;
        KTM_EXPECT_FALSE(PerformanceCollector::should_include_network_interface(sw_virt));
    }
}

static void test_power_plans_api() {
    auto plans = SystemController::list_power_plans();
    KTM_EXPECT_GE(plans.size(), 1u);
    int active_count = 0;
    for (const auto& p : plans) {
        KTM_EXPECT_FALSE(p.guid.empty());
        KTM_EXPECT_FALSE(p.name.empty());
        if (p.active) ++active_count;
    }
    KTM_EXPECT_EQ(active_count, 1);

    // Invalid GUIDs must fail cleanly without touching system state
    KTM_EXPECT_FALSE(SystemController::set_active_power_plan("not-a-guid").ok());
    KTM_EXPECT_FALSE(SystemController::set_active_power_plan("overlay:bad-guid").ok());
}

static void test_disk_bus_label_and_perf_colors() {
    DiskPerformance d;
    d.media_type = DiskMediaType::HDD;
    d.bus_type = 11; // BusTypeSata
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("HDD (SATA)"));

    d.media_type = DiskMediaType::SSD;
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("SSD (SATA)"));

    d.media_type = DiskMediaType::NVMe;
    d.bus_type = 17;
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("SSD (NVMe)"));

    d.bus_type = 7; // BusTypeUsb — even flash drives misreporting seek penalty still show USB
    d.media_type = DiskMediaType::RemovableUSB;
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("USB (USB)"));
    d.media_type = DiskMediaType::SSD;
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("USB (USB)"));
    d.media_type = DiskMediaType::HDD;
    KTM_EXPECT_EQ(disk_media_bus_label(d), std::string("HDD (USB)"));

    KTM_EXPECT_TRUE(disk_bus_type_name(11) != nullptr && std::string(disk_bus_type_name(11)) == "SATA");
    KTM_EXPECT_TRUE(disk_bus_type_name(7) != nullptr && std::string(disk_bus_type_name(7)) == "USB");
    KTM_EXPECT_TRUE(disk_bus_type_name(0) == nullptr);

    wchar_t tmp_dir[MAX_PATH]{};
    KTM_EXPECT_TRUE(::GetTempPathW(MAX_PATH, tmp_dir) > 0);
    wchar_t cfg_path_w[MAX_PATH]{};
    ::swprintf(cfg_path_w, MAX_PATH, L"%sktm_test_colors_%lu.ini", tmp_dir, ::GetCurrentProcessId());
    char cfg_path[MAX_PATH * 2]{};
    ::WideCharToMultiByte(CP_UTF8, 0, cfg_path_w, -1, cfg_path, sizeof(cfg_path), nullptr, nullptr);

    AppConfig in;
    in.perf_colors = {0x123456u, 0xABCDEFu, 0x000000u, 0xFFFFFFu, 0x117DBBu, 0x8B12AEu, 0x52B748u, 0x0082FCu};
    KTM_EXPECT_TRUE(AppConfig::save(in, cfg_path));
    AppConfig out = AppConfig::load(cfg_path);
    KTM_EXPECT_EQ(out.perf_colors.size(), in.perf_colors.size());
    if (out.perf_colors.size() == in.perf_colors.size()) {
        for (size_t i = 0; i < in.perf_colors.size(); ++i) {
            KTM_EXPECT_EQ(out.perf_colors[i], in.perf_colors[i]);
        }
    }
    ::DeleteFileW(cfg_path_w);
}

static void test_binary_signature_inspection() {
    // Empty and non-existent paths must return Unknown (never misclassified as Unsigned/Invalid)
    KTM_EXPECT_EQ(BinarySignatureCache::inspect_file_sync(""), SignatureStatus::Unknown);
    KTM_EXPECT_EQ(BinarySignatureCache::inspect_file_sync("C:\\non_existent_ktm_binary_12345.exe"), SignatureStatus::Unknown);

    // Windows system binary (Catalog-signed) must pass real WinVerifyTrust verification as Signed
    KTM_EXPECT_EQ(BinarySignatureCache::inspect_file_sync("C:\\Windows\\System32\\svchost.exe"), SignatureStatus::Signed);

    // Current unit-test executable (locally built without Authenticode signature) must be Unsigned
    wchar_t self_w[MAX_PATH]{};
    KTM_EXPECT_TRUE(::GetModuleFileNameW(nullptr, self_w, MAX_PATH) > 0);
    char self_u8[MAX_PATH * 3]{};
    ::WideCharToMultiByte(CP_UTF8, 0, self_w, -1, self_u8, sizeof(self_u8), nullptr, nullptr);
    KTM_EXPECT_EQ(BinarySignatureCache::inspect_file_sync(self_u8), SignatureStatus::Unsigned);

    // Construct a copy of self with a forged/bogus WIN_CERTIFICATE security directory:
    // must NOT be accepted as Signed, must be flagged as Invalid (red).
    wchar_t tmp_dir[MAX_PATH]{};
    KTM_EXPECT_TRUE(::GetTempPathW(MAX_PATH, tmp_dir) > 0);
    wchar_t forged_w[MAX_PATH]{};
    ::swprintf(forged_w, MAX_PATH, L"%sktm_forged_sig_%lu.exe", tmp_dir, ::GetCurrentProcessId());
    if (::CopyFileW(self_w, forged_w, FALSE)) {
        HANDLE hf = ::CreateFileW(forged_w, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        KTM_EXPECT_TRUE(hf != INVALID_HANDLE_VALUE);
        if (hf != INVALID_HANDLE_VALUE) {
            IMAGE_DOS_HEADER dos{};
            DWORD rw = 0;
            ::ReadFile(hf, &dos, sizeof(dos), &rw, nullptr);
            LARGE_INTEGER end_pos{};
            ::SetFilePointerEx(hf, LARGE_INTEGER{}, &end_pos, FILE_END);
            // Append bogus WIN_CERTIFICATE blob (length=32, revision=0x0200, type=PKCS_SIGNED_DATA=2)
            uint8_t fake_cert[32]{};
            uint32_t clen = 32;
            uint16_t crev = 0x0200;
            uint16_t ctype = 0x0002;
            std::memcpy(fake_cert + 0, &clen, 4);
            std::memcpy(fake_cert + 4, &crev, 2);
            std::memcpy(fake_cert + 6, &ctype, 2);
            ::WriteFile(hf, fake_cert, sizeof(fake_cert), &rw, nullptr);

            // Patch PE64 OptionalHeader DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY]
            const LONG sec_dir_off = dos.e_lfanew + 4 + static_cast<LONG>(sizeof(IMAGE_FILE_HEADER)) +
                                     static_cast<LONG>(offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory)) +
                                     static_cast<LONG>(IMAGE_DIRECTORY_ENTRY_SECURITY * sizeof(IMAGE_DATA_DIRECTORY));
            IMAGE_DATA_DIRECTORY dir{};
            dir.VirtualAddress = static_cast<DWORD>(end_pos.QuadPart);
            dir.Size = sizeof(fake_cert);
            LARGE_INTEGER patch_pos{};
            patch_pos.QuadPart = sec_dir_off;
            ::SetFilePointerEx(hf, patch_pos, nullptr, FILE_BEGIN);
            ::WriteFile(hf, &dir, sizeof(dir), &rw, nullptr);
            ::CloseHandle(hf);

            char forged_u8[MAX_PATH * 3]{};
            ::WideCharToMultiByte(CP_UTF8, 0, forged_w, -1, forged_u8, sizeof(forged_u8), nullptr, nullptr);
            KTM_EXPECT_EQ(BinarySignatureCache::inspect_file_sync(forged_u8), SignatureStatus::Invalid);
        }
        ::DeleteFileW(forged_w);
    }
}

static void test_history_precision_and_reuse() {
    AppHistoryCollector history;
    history.stop(); // Synthetic data only. Do not fetch live SRUM history.
    const auto system_reset = history.effective_reset_time_ft();
    history.set_reset_time_ft(0);
    KTM_EXPECT_EQ(history.effective_reset_time_ft(), system_reset);
    history.set_reset_time_ft(42);
    KTM_EXPECT_EQ(history.effective_reset_time_ft(), std::max<uint64_t>(42, system_reset));
    history.reset_history();
    ProcessInfo p{};
    p.pid = 5252;
    p.name = "history-a.exe";
    p.create_time_100ns = 500;
    std::vector<AppHistoryEntry> rows;
    auto sample = [&](uint64_t cpu) -> uint64_t {
        p.cpu_time_100ns = cpu;
        history.collect({p}, 1.0, rows);
        for (const auto& row : rows) if (row.app_name == p.name) return row.cpu_time_ms;
        return UINT64_MAX;
    };
    KTM_EXPECT_EQ(sample(100000), 0u);
    for (unsigned i = 1; i <= 10; ++i) KTM_EXPECT_EQ(sample(100000 + 5000 * i), i / 2);
    p.name = "history-b.exe";
    p.create_time_100ns = 700;
    KTM_EXPECT_EQ(sample(250000), 0u);
    KTM_EXPECT_EQ(sample(270000), 2u);
    p.create_time_100ns = 900;
    KTM_EXPECT_EQ(sample(20000), 2u);
    KTM_EXPECT_EQ(sample(70000), 7u);
    KTM_EXPECT_EQ(sample(75000), 7u);
    history.reset_history();
    KTM_EXPECT_EQ(sample(75000), 0u);
    KTM_EXPECT_EQ(sample(80000), 0u);
    KTM_EXPECT_EQ(sample(85000), 1u);
}

static void test_count_validation() {
    uint32_t parsed = 0;
    for (auto invalid : {"", "0", "1.2", "+3", "-1", "9a", " 1", "4294967296"}) {
        KTM_EXPECT_FALSE(parse_positive_count(invalid, parsed));
    }
    KTM_EXPECT_TRUE(parse_positive_count("15", parsed));
    KTM_EXPECT_EQ(parsed, 15u);
}

static void test_service_startup_type_sort() {
    SystemSnapshot snap;
    ServiceInfo s1; s1.name = "svc_manual"; s1.startup_type = ServiceStartupType::Manual;
    ServiceInfo s2; s2.name = "svc_auto"; s2.startup_type = ServiceStartupType::Automatic;
    ServiceInfo s3; s3.name = "svc_disabled"; s3.startup_type = ServiceStartupType::Disabled;
    ServiceInfo s4; s4.name = "svc_delayed"; s4.startup_type = ServiceStartupType::AutomaticDelayed;
    snap.services = {s1, s2, s3, s4};

    auto asc = SnapshotQuery::query_services(snap, ServiceSortColumn::StartupType, {"", false});
    KTM_EXPECT_EQ(asc.size(), 4u);
    KTM_EXPECT_EQ(asc[0]->name, std::string("svc_auto"));
    KTM_EXPECT_EQ(asc[1]->name, std::string("svc_delayed"));
    KTM_EXPECT_EQ(asc[2]->name, std::string("svc_manual"));
    KTM_EXPECT_EQ(asc[3]->name, std::string("svc_disabled"));

    auto desc = SnapshotQuery::query_services(snap, ServiceSortColumn::StartupType, {"", true});
    KTM_EXPECT_EQ(desc[0]->name, std::string("svc_disabled"));
    KTM_EXPECT_EQ(desc[3]->name, std::string("svc_auto"));
}

static void test_connection_classify_and_proxy_topology() {
    auto mk = [](const char* proto, const char* laddr, uint16_t lport,
                 const char* raddr, uint16_t rport, const char* state,
                 uint32_t pid, const char* proc) {
        NetworkConnectionInfo c;
        c.protocol = proto;
        c.local_addr = laddr;
        c.local_port = lport;
        c.remote_addr = raddr;
        c.remote_port = rport;
        c.state = state;
        c.pid = pid;
        c.process_name = proc;
        return c;
    };

    const auto c_listen = mk("TCP", "127.0.0.1", 7890, "0.0.0.0", 0, "LISTEN", 200, "mihomo.exe");
    const auto c_udp = mk("UDP", "0.0.0.0", 5353, "*", 0, "-", 100, "svchost.exe");
    const auto c_loop = mk("TCP", "127.0.0.1", 51000, "127.0.0.1", 7890, "ESTABLISHED", 300, "chrome.exe");
    const auto c_loop6 = mk("TCPv6", "::1", 51001, "::1", 7890, "ESTABLISHED", 300, "chrome.exe");
    const auto c_chain_listen = mk("TCP", "127.0.0.1", 10808, "0.0.0.0", 0, "LISTEN", 250, "v2ray.exe");
    const auto c_chain_hop = mk("TCP", "127.0.0.1", 52000, "127.0.0.1", 10808, "ESTABLISHED", 200, "mihomo.exe");
    const auto c_out = mk("TCP", "192.168.1.10", 53000, "1.2.3.4", 443, "ESTABLISHED", 250, "v2ray.exe");

    KTM_EXPECT_EQ(static_cast<int>(classify_connection(c_listen)), static_cast<int>(ConnectionDirection::Listening));
    KTM_EXPECT_EQ(static_cast<int>(classify_connection(c_udp)), static_cast<int>(ConnectionDirection::Listening));
    KTM_EXPECT_EQ(static_cast<int>(classify_connection(c_loop)), static_cast<int>(ConnectionDirection::Loopback));
    KTM_EXPECT_EQ(static_cast<int>(classify_connection(c_loop6)), static_cast<int>(ConnectionDirection::Loopback));
    KTM_EXPECT_EQ(static_cast<int>(classify_connection(c_out)), static_cast<int>(ConnectionDirection::Outbound));

    auto parsed_ports = parse_local_proxy_ports("http=127.0.0.1:7890;https=[::1]:7891;socks=10.0.0.2:1080");
    KTM_EXPECT_EQ(parsed_ports.size(), 2u);
    KTM_EXPECT_EQ(parsed_ports[0], static_cast<uint16_t>(7890));
    KTM_EXPECT_EQ(parsed_ports[1], static_cast<uint16_t>(7891));

    SystemProxyInfo sp;
    sp.enabled = true;
    sp.raw_server = "127.0.0.1:7890";
    sp.local_ports = {7890};

    std::vector<NetworkConnectionInfo> conns{c_listen, c_udp, c_loop, c_loop6, c_chain_listen, c_chain_hop, c_out};
    auto graph = build_proxy_topology(conns, sp);
    KTM_EXPECT_EQ(graph.total_listening, 3u);
    KTM_EXPECT_EQ(graph.total_loopback, 3u);
    KTM_EXPECT_EQ(graph.total_outbound, 1u);
    KTM_EXPECT_EQ(graph.clients.size(), 1u);
    KTM_EXPECT_EQ(graph.clients[0].pid, 300u);
    KTM_EXPECT_EQ(graph.clients[0].total_connections, 2u);
    KTM_EXPECT_EQ(graph.proxies.size(), 2u);
    KTM_EXPECT_TRUE(graph.proxies[0].is_system_proxy);
    KTM_EXPECT_EQ(graph.proxies[0].pid, 200u);
    KTM_EXPECT_EQ(graph.upstreams.size(), 1u);
    KTM_EXPECT_EQ(graph.upstreams[0].endpoint, std::string("1.2.3.4:443"));
    KTM_EXPECT_EQ(graph.edges.size(), 3u);

    auto mermaid = export_proxy_topology_mermaid(graph);
    KTM_EXPECT_TRUE(mermaid.find("flowchart LR") != std::string::npos);
    KTM_EXPECT_TRUE(mermaid.find("chrome.exe") != std::string::npos);
    KTM_EXPECT_TRUE(mermaid.find("mihomo.exe") != std::string::npos);
    KTM_EXPECT_TRUE(mermaid.find("1.2.3.4:443") != std::string::npos);
}

int main() {
    ktm::test::run_test("HistoryPrecisionAndReuse", test_history_precision_and_reuse);
    ktm::test::run_test("CountValidation", test_count_validation);
    ktm::test::run_test("ServiceStartupTypeSort", test_service_startup_type_sort);
    ktm::test::run_test("ConnectionClassifyAndProxyTopology", test_connection_classify_and_proxy_topology);
    ktm::test::run_test("DiskBusLabelAndPerfColors", test_disk_bus_label_and_perf_colors);
    ktm::test::run_test("WslAgentArguments", test_wsl_agent_arguments);
    ktm::test::run_test("WslBusyDisconnect", test_wsl_busy_disconnect);
    ktm::test::run_test("RingBuffer", test_ring_buffer);
    ktm::test::run_test("CpuPercentFormula", test_cpu_percent_formula);
    ktm::test::run_test("ProcessGrouping", test_process_grouping);
    ktm::test::run_test("PowerTrendAndGpuEngineAggregation", test_power_trend_and_gpu_engine_aggregation);
    ktm::test::run_test("BinarySignatureInspection", test_binary_signature_inspection);
    ktm::test::run_test("SnapshotQuerySortAndSearch", test_snapshot_query_sort_and_search);
    ktm::test::run_test("AppConfigRoundTrip", test_app_config_roundtrip);
    ktm::test::run_test("AppHistoryAndUacApi", test_app_history_and_uac_api);
    ktm::test::run_test("UpdaterSemVerProxyAndSha256", test_updater_semver_proxy_and_sha256);
    ktm::test::run_test("NetworkInterfaceFiltering", test_network_interface_filtering);
    ktm::test::run_test("PowerPlansApi", test_power_plans_api);
    return ktm::test::summarize_tests();
}
