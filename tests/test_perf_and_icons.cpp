#include "test_harness.hpp"

#include "ktm/engine.hpp"
#include "ktm/icon_cache.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <unordered_set>
#include <Windows.h>

using namespace ktm;

static void test_icon_cache_extraction_and_gdi_leak() {
    IconCache cache;

    // Warm-up Shell32 system icon list (first call initializes process-wide shell GDI cache)
    auto explorer_sm = cache.get_icon_for_path("C:\\Windows\\explorer.exe", false);
    auto explorer_lg = cache.get_icon_for_path("C:\\Windows\\explorer.exe", true);
    auto cmd_sm = cache.get_icon_for_path("C:\\Windows\\System32\\cmd.exe", false);
    auto fallback = cache.get_icon_for_path("C:\\NonExistent\\FakeApp.exe", false);

    KTM_EXPECT_TRUE(explorer_sm != nullptr && explorer_sm->valid());
    KTM_EXPECT_TRUE(explorer_lg != nullptr && explorer_lg->valid());
    KTM_EXPECT_TRUE(cmd_sm != nullptr && cmd_sm->valid());
    KTM_EXPECT_TRUE(fallback != nullptr && fallback->valid());

    // Cache hit returns exact same shared_ptr
    auto explorer_sm2 = cache.get_icon_for_path("c:\\windows\\EXPLORER.EXE", false);
    KTM_EXPECT_EQ(explorer_sm.get(), explorer_sm2.get());
    KTM_EXPECT_EQ(cache.cached_count(), 4u);

    // Check at least some non-zero alpha pixels in explorer icon
    bool has_visible_pixel = false;
    for (std::size_t i = 3; i < explorer_sm->pixels.size(); i += 4) {
        if (explorer_sm->pixels[i] > 0) {
            has_visible_pixel = true;
            break;
        }
    }
    KTM_EXPECT_TRUE(has_visible_pixel);

    // Measure GDI delta strictly across 25 repeated extractions after warm-up
    DWORD gdi_before = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    const char* paths[] = {
        "C:\\Windows\\System32\\notepad.exe",
        "C:\\Windows\\System32\\taskmgr.exe",
        "C:\\Windows\\System32\\regedit.exe",
        "C:\\Windows\\System32\\svchost.exe",
        "C:\\Windows\\System32\\mmc.exe"
    };
    for (int round = 0; round < 5; ++round) {
        cache.clear();
        for (const char* p : paths) {
            auto img = cache.get_icon_for_path(p, false);
            KTM_EXPECT_TRUE(img != nullptr && img->valid());
        }
    }

    DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    int gdi_delta = static_cast<int>(gdi_after) - static_cast<int>(gdi_before);
    std::printf("  [INFO] IconCache GDI objects delta after 25 extractions: %d (before=%lu, after=%lu)\n",
                gdi_delta, static_cast<unsigned long>(gdi_before), static_cast<unsigned long>(gdi_after));
    KTM_EXPECT_LE(gdi_delta, 4);
}

static void test_admin_privileged_features() {
    TaskManagerEngine engine;
    auto snap1 = engine.sample_once(SampleMask::All);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto snap2 = engine.sample_once(SampleMask::All);

    KTM_EXPECT_TRUE(snap2 != nullptr);
    std::printf("  [INFO] Elevated=%s | ETW Net Active=%s\n",
                snap2->is_elevated ? "Yes" : "No",
                engine.is_network_etw_active() ? "Yes" : "No");

    if (snap2->is_elevated) {
        KTM_EXPECT_TRUE(engine.is_network_etw_active());

        // Under Admin + SeDebugPrivilege, we should resolve image paths & integrity levels for most processes
        std::size_t with_path = 0;
        std::size_t with_integrity = 0;
        std::size_t with_windows = 0;
        for (const auto& p : snap2->processes) {
            if (!p.image_path.empty()) ++with_path;
            if (p.integrity != IntegrityLevel::Unknown) ++with_integrity;
            if (!p.windows.empty()) ++with_windows;
        }
        std::printf("  [INFO] Admin process resolution: %zu/%zu with image_path, %zu with integrity, %zu with visible windows\n",
                    with_path, snap2->processes.size(), with_integrity, with_windows);
        KTM_EXPECT_GE(with_path, snap2->processes.size() / 2);
        KTM_EXPECT_GE(with_integrity, snap2->processes.size() / 2);
    }

    // GPU deduplication check (no duplicate GPU LUIDs or names)
    std::unordered_set<uint64_t> gpu_luids;
    for (const auto& g : snap2->performance.gpus) {
        KTM_EXPECT_TRUE(gpu_luids.insert(g.luid).second);
        std::printf("  [INFO] GPU%u: %s (Driver: %s)\n", g.index, g.name.c_str(), g.driver_version.c_str());
    }

    // Disk capacity must be non-zero for all detected disks
    for (const auto& d : snap2->performance.disks) {
        KTM_EXPECT_GE(d.capacity_bytes, 1ULL);
    }

    // Hybrid P/E core flags (empty on uniform CPUs, else per-logical-processor binary classification)
    const auto& cpu = snap2->performance.cpu;
    if (!cpu.logical_is_p_core.empty()) {
        KTM_EXPECT_GE(cpu.logical_is_p_core.size(), static_cast<size_t>(cpu.logical_processors));
        for (uint8_t flag : cpu.logical_is_p_core) {
            KTM_EXPECT_TRUE(flag == 0 || flag == 1);
        }
    }
}

static void test_sampling_performance_and_handle_leak() {
    TaskManagerEngine engine;

    // Warm-up ticks (populates static caches, PDH, DXGI)
    engine.sample_once(SampleMask::All);
    engine.sample_once(SampleMask::Processes | SampleMask::Performance);

    DWORD handles_before = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &handles_before);

    constexpr int kTicks = 15;
    double total_ms = 0.0;
    double max_ms = 0.0;

    for (int i = 0; i < kTicks; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        auto snap = engine.sample_once(SampleMask::Processes | SampleMask::Performance);
        auto t1 = std::chrono::steady_clock::now();
        KTM_EXPECT_TRUE(snap != nullptr);
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        total_ms += ms;
        if (ms > max_ms) max_ms = ms;
    }

    DWORD handles_after = 0;
    ::GetProcessHandleCount(::GetCurrentProcess(), &handles_after);
    int handle_delta = static_cast<int>(handles_after) - static_cast<int>(handles_before);
    double avg_ms = total_ms / static_cast<double>(kTicks);

    std::printf("  [PERF] %d ticks: avg=%.2f ms, max=%.2f ms | handle delta=%d (before=%lu, after=%lu)\n",
                kTicks, avg_ms, max_ms, handle_delta,
                static_cast<unsigned long>(handles_before),
                static_cast<unsigned long>(handles_after));

    // Steady-state tick must stay well under 150ms and leak zero handles
    KTM_EXPECT_LE(avg_ms, 150.0);
    KTM_EXPECT_LE(handle_delta, 4);
}

static void test_icon_cache_async_extraction() {
    IconCache cache;
    std::atomic<int> ready_calls{0};
    cache.set_async_ready_callback([&ready_calls]() { ready_calls.fetch_add(1); });

    const std::string paths[] = {
        "C:\\Windows\\notepad.exe",
        "C:\\Windows\\regedit.exe",
        "C:\\Windows\\System32\\calc.exe",
        "C:\\NonExistent\\AsyncFake.exe",
    };

    // First call must not block on extraction: it only queues work (cache miss -> nullptr)
    for (const auto& p : paths) {
        KTM_EXPECT_TRUE(cache.try_get_icon_for_path(p, false) == nullptr);
    }
    // Duplicate requests while in flight are coalesced (non-blocking, no second queue entry)
    (void)cache.try_get_icon_for_path(paths[0], false);
    // Empty path resolves to the default icon immediately
    auto def = cache.try_get_icon_for_path("", false);
    KTM_EXPECT_TRUE(def != nullptr && def->valid());

    bool all_ready = false;
    for (int i = 0; i < 200 && !all_ready; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        all_ready = true;
        for (const auto& p : paths) {
            auto img = cache.try_get_icon_for_path(p, false);
            if (!img) { all_ready = false; break; }
            KTM_EXPECT_TRUE(img->valid());
        }
    }
    KTM_EXPECT_TRUE(all_ready);
    KTM_EXPECT_TRUE(ready_calls.load() >= 1);
    // Async results land in the same cache as the synchronous API
    auto sync_hit = cache.get_icon_for_path("c:\\windows\\NOTEPAD.EXE", false);
    KTM_EXPECT_EQ(sync_hit.get(), cache.try_get_icon_for_path(paths[0], false).get());

    // Destruction with queued work must join cleanly
    IconCache tmp;
    for (int i = 0; i < 32; ++i) {
        (void)tmp.try_get_icon_for_path("C:\\NonExistent\\Burst" + std::to_string(i) + ".exe", false);
    }
}

int main() {
    ktm::test::run_test("IconCacheExtractionAndGdiLeak", test_icon_cache_extraction_and_gdi_leak);
    ktm::test::run_test("IconCacheAsyncExtraction", test_icon_cache_async_extraction);
    ktm::test::run_test("AdminPrivilegedFeatures", test_admin_privileged_features);
    ktm::test::run_test("SamplingPerformanceAndHandleLeak", test_sampling_performance_and_handle_leak);
    return ktm::test::summarize_tests();
}
