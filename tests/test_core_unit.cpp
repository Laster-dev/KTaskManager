#include "test_harness.hpp"

#include "ktm/models.hpp"
#include "ktm/process_collector.hpp"
#include "ktm/query.hpp"
#include "ktm/types.hpp"

using namespace ktm;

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

    ProcessInfo svchost;
    svchost.pid = 200;
    svchost.name = "svchost.exe";
    svchost.display_name = "Host Process for Windows Services";
    svchost.category = ProcessCategory::Windows;
    svchost.cpu_percent = 1.0;
    svchost.private_working_set_bytes = 20 * 1024 * 1024ULL;
    procs.push_back(svchost);

    auto groups = ProcessCollector::build_process_groups(procs);
    // PID 0 excluded, two chrome.exe merged -> 2 groups total
    KTM_EXPECT_EQ(groups.size(), 2u);

    const ProcessGroup* chrome_grp = nullptr;
    for (const auto& g : groups) {
        if (g.group_key == "chrome.exe") {
            chrome_grp = &g;
        }
    }
    KTM_EXPECT_TRUE(chrome_grp != nullptr);
    if (chrome_grp) {
        KTM_EXPECT_EQ(chrome_grp->category, ProcessCategory::App);
        KTM_EXPECT_EQ(chrome_grp->primary_pid, 101u);
        KTM_EXPECT_EQ(chrome_grp->child_pids.size(), 2u);
        KTM_EXPECT_NEAR(chrome_grp->cpu_percent, 10.0, 1e-5);
        KTM_EXPECT_EQ(chrome_grp->memory_bytes, 300 * 1024 * 1024ULL);
        KTM_EXPECT_TRUE(chrome_grp->any_efficiency_mode);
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
}

int main() {
    ktm::test::run_test("RingBuffer", test_ring_buffer);
    ktm::test::run_test("CpuPercentFormula", test_cpu_percent_formula);
    ktm::test::run_test("ProcessGrouping", test_process_grouping);
    ktm::test::run_test("SnapshotQuerySortAndSearch", test_snapshot_query_sort_and_search);
    return ktm::test::summarize_tests();
}
