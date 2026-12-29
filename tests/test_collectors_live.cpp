#include "test_harness.hpp"

#include "ktm/engine.hpp"

#include <atomic>
#include <chrono>
#include <latch>
#include <thread>
#include <Windows.h>

using namespace ktm;

static void test_live_dual_sample() {
    TaskManagerEngine engine;

    auto snap1 = engine.sample_once();
    KTM_EXPECT_TRUE(snap1 != nullptr);
    KTM_EXPECT_EQ(snap1->sequence_id, 1u);

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    auto snap2 = engine.sample_once();
    KTM_EXPECT_TRUE(snap2 != nullptr);
    KTM_EXPECT_EQ(snap2->sequence_id, 2u);
    KTM_EXPECT_GE(snap2->sample_interval_sec, 0.3);

    // 1. Processes & Groups
    KTM_EXPECT_GE(snap2->processes.size(), 10u);
    KTM_EXPECT_GE(snap2->process_groups.size(), 5u);

    const uint32_t self_pid = ::GetCurrentProcessId();
    const ProcessInfo* self = SnapshotQuery::find_process_by_pid(*snap2, self_pid);
    KTM_EXPECT_TRUE(self != nullptr);
    if (self) {
        KTM_EXPECT_FALSE(self->name.empty());
        KTM_EXPECT_FALSE(self->image_path.empty());
        KTM_EXPECT_GE(self->working_set_bytes, 1024u);
        KTM_EXPECT_GE(self->thread_count, 1u);
    }

    const ProcessInfo* sys_proc = SnapshotQuery::find_process_by_pid(*snap2, 4);
    KTM_EXPECT_TRUE(sys_proc != nullptr);

    // 2. CPU Performance
    const auto& cpu = snap2->performance.cpu;
    KTM_EXPECT_FALSE(cpu.name.empty());
    KTM_EXPECT_GE(cpu.physical_cores, 1u);
    KTM_EXPECT_GE(cpu.logical_processors, cpu.physical_cores);
    KTM_EXPECT_GE(cpu.total_utilization, 0.0);
    KTM_EXPECT_LE(cpu.total_utilization, 100.0);
    KTM_EXPECT_EQ(cpu.per_core_utilization.size(), static_cast<std::size_t>(cpu.logical_processors));
    KTM_EXPECT_EQ(cpu.total_history.size(), 2u);
    KTM_EXPECT_GE(cpu.process_count, 10u);
    KTM_EXPECT_GE(cpu.uptime_seconds, 1u);

    // 3. Memory Performance
    const auto& mem = snap2->performance.memory;
    KTM_EXPECT_GE(mem.total_physical_bytes, 512ULL * 1024ULL * 1024ULL);
    KTM_EXPECT_GE(mem.in_use_bytes, 1ULL);
    KTM_EXPECT_GE(mem.commit_limit_bytes, mem.total_physical_bytes);
    KTM_EXPECT_GE(mem.utilization_percent, 0.1);
    KTM_EXPECT_LE(mem.utilization_percent, 100.0);
    KTM_EXPECT_EQ(mem.history.size(), 2u);

    // 4. Disks, Networks, GPUs
    KTM_EXPECT_GE(snap2->performance.disks.size(), 1u);
    if (!snap2->performance.disks.empty()) {
        KTM_EXPECT_FALSE(snap2->performance.disks[0].name.empty());
    }
    KTM_EXPECT_GE(snap2->performance.gpus.size(), 1u);
    if (!snap2->performance.gpus.empty()) {
        KTM_EXPECT_FALSE(snap2->performance.gpus[0].name.empty());
    }

    // 5. Services
    KTM_EXPECT_GE(snap2->services.size(), 20u);
    bool found_core_svc = false;
    for (const auto& s : snap2->services) {
        if (s.name == "EventLog" || s.name == "RpcSs" || s.name == "Schedule") {
            found_core_svc = true;
            break;
        }
    }
    KTM_EXPECT_TRUE(found_core_svc);

    // 6. Users
    KTM_EXPECT_GE(snap2->users.size(), 1u);

    // 7. App History (resettable)
    engine.reset_app_history();

    std::printf("  [INFO] Live snapshot verified: %zu procs, %zu groups, %zu services, %zu disks, %zu nets, %zu gpus, %zu users, %zu startup\n",
                snap2->processes.size(),
                snap2->process_groups.size(),
                snap2->services.size(),
                snap2->performance.disks.size(),
                snap2->performance.networks.size(),
                snap2->performance.gpus.size(),
                snap2->users.size(),
                snap2->startup_apps.size());
}

static void test_async_sampling_lifecycle() {
    TaskManagerEngine engine;
    std::atomic<int> received{0};
    uint64_t tok = engine.subscribe([&](const SnapshotPtr& snap) {
        if (snap) {
            received.fetch_add(1, std::memory_order_relaxed);
        }
    });

    engine.start(UpdateSpeed::High);
    KTM_EXPECT_TRUE(engine.is_running());

    // Wait up to 3 seconds for at least 2 async ticks
    for (int i = 0; i < 30 && received.load() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    engine.stop();
    KTM_EXPECT_FALSE(engine.is_running());
    engine.unsubscribe(tok);

    KTM_EXPECT_GE(received.load(), 2);
    KTM_EXPECT_TRUE(engine.latest_snapshot() != nullptr);
}

static void test_callback_reset_and_reentry() {
    TaskManagerEngine engine;
    const auto mask = SampleMask::Processes;
    engine.sample_once(mask);
    std::vector<uint64_t> delivered;
    auto token = engine.subscribe([&](const SnapshotPtr& snap) {
        delivered.push_back(snap->sequence_id);
        if (delivered.size() == 1) {
            engine.reset_app_history();
            engine.sample_once(mask);
            KTM_EXPECT_EQ(delivered.size(), 1u); // nested publication is queued
        }
    });
    engine.sample_once(mask);
    engine.sample_once(mask);
    engine.unsubscribe(token);
    engine.stop();
    KTM_EXPECT_EQ(delivered, (std::vector<uint64_t>{2, 3, 4}));
    KTM_EXPECT_TRUE(engine.app_history_reset_time_ft() != 0);
}

static void test_slow_subscriber_and_cancellation() {
    TaskManagerEngine engine;
    std::latch entered{1}, resume{1};
    unsigned blocked_calls = 0;
    std::vector<uint64_t> delivered;
    auto slow = engine.subscribe([&](const SnapshotPtr&) {
        if (++blocked_calls == 1) {
            entered.count_down();
            resume.wait();
        }
    });
    auto active = engine.subscribe([&](const SnapshotPtr& s) { delivered.push_back(s->sequence_id); });
    std::thread publisher([&] { engine.sample_once(SampleMask::Performance); });
    entered.wait();
    std::vector<std::weak_ptr<const SystemSnapshot>> queued;
    for (int i = 0; i < 15; ++i) queued.push_back(engine.sample_once(SampleMask::Performance));
    engine.unsubscribe(slow);
    unsigned retained = 0;
    for (const auto& weak : queued) if (!weak.expired()) ++retained;
    resume.count_down();
    publisher.join();
    KTM_EXPECT_EQ(retained, 8u);
    KTM_EXPECT_EQ(blocked_calls, 1u);
    KTM_EXPECT_EQ(delivered, (std::vector<uint64_t>{1, 9, 10, 11, 12, 13, 14, 15, 16}));
    engine.unsubscribe(active);

    unsigned nested_calls = 0;
    uint64_t self = 0;
    self = engine.subscribe([&](const SnapshotPtr&) {
        ++nested_calls;
        engine.sample_once(SampleMask::Performance);
        engine.unsubscribe(self);
    });
    engine.sample_once(SampleMask::Performance);
    KTM_EXPECT_EQ(nested_calls, 1u);
}

static void test_idle_mask_and_wakeup() {
    TaskManagerEngine engine;
    const auto idle = static_cast<SampleMask>(0);
    KTM_EXPECT_TRUE(!engine.sample_once(idle));
    auto baseline = engine.sample_once(SampleMask::Processes);
    KTM_EXPECT_EQ(engine.sample_once(idle), baseline);
    std::atomic<unsigned> count{0};
    auto token = engine.subscribe([&](const SnapshotPtr&) {
        engine.set_active_mask(idle);
        engine.reset_app_history();
        ++count;
    });
    engine.set_active_mask(idle);
    engine.start(UpdateSpeed::High);
    std::this_thread::sleep_for(std::chrono::milliseconds(620));
    KTM_EXPECT_EQ(count.load(), 0u);
    KTM_EXPECT_EQ(engine.latest_snapshot(), baseline);
    for (unsigned expected : {1u, 2u}) {
        engine.set_active_mask(SampleMask::Performance);
        for (int i = 0; i < 100 && count.load() < expected; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        KTM_EXPECT_EQ(count.load(), expected);
        KTM_EXPECT_EQ(engine.latest_snapshot()->sequence_id, baseline->sequence_id + expected);
    }
    engine.stop();
    engine.unsubscribe(token);
    KTM_EXPECT_FALSE(engine.is_running());
}

int main() {
    ktm::test::run_test("CallbackResetAndReentry", test_callback_reset_and_reentry);
    ktm::test::run_test("SlowSubscriberAndCancellation", test_slow_subscriber_and_cancellation);
    ktm::test::run_test("IdleMaskAndWakeup", test_idle_mask_and_wakeup);
    ktm::test::run_test("LiveDualSampleAllCollectors", test_live_dual_sample);
    ktm::test::run_test("AsyncSamplingLifecycle", test_async_sampling_lifecycle);
    return ktm::test::summarize_tests();
}
