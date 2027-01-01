#include "ktm/engine.hpp"
#include "ktm/app_history_collector.hpp"
#include "ktm/connection_collector.hpp"
#include "ktm/network_monitor.hpp"
#include "ktm/performance_collector.hpp"
#include "ktm/process_collector.hpp"
#include "ktm/service_collector.hpp"
#include "ktm/startup_collector.hpp"
#include "ktm/user_collector.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ktm {

struct TaskManagerEngine::Impl {
    ProcessCollector process_collector;
    std::unique_ptr<PerformanceCollector> perf_collector;
    AppHistoryCollector app_history_collector;
    StartupCollector startup_collector;
    UserCollector user_collector;
    ServiceCollector service_collector;
    ConnectionCollector connection_collector;
    ProcessNetworkMonitor net_monitor;
    IconCache icons;
    BinarySignatureCache signatures;

    std::mutex sample_mutex;
    struct Notification {
        SnapshotPtr snapshot;
        std::vector<std::weak_ptr<SnapshotCallback>> callbacks;
    };
    static constexpr size_t kMaxPendingNotifications = 8;
    std::deque<Notification> notifications;
    bool notifying = false;
    uint64_t sequence_id = 0;
    uint64_t last_sample_ms = 0;
    SampleTimes sample_times_ms;
    bool elevated = false;

    // Cached slower-changing tabs to minimize per-tick latency
    std::vector<StartupAppInfo> cached_startup;
    uint64_t last_startup_refresh_ms = 0;
    std::atomic<bool> startup_dirty{false};
    std::vector<ServiceInfo> cached_services;
    uint64_t last_services_refresh_ms = 0;
    std::vector<AppHistoryEntry> cached_app_history;
    std::vector<UserSessionInfo> cached_users;
    std::vector<NetworkConnectionInfo> cached_connections;
    PerformanceSnapshot cached_perf;
    std::vector<ProcessInfo> cached_procs;
    std::vector<ProcessGroup> cached_groups;

    mutable std::mutex snapshot_mutex;
    SnapshotPtr latest;

    std::mutex sub_mutex;
    uint64_t next_sub_token = 1;
    std::unordered_map<uint64_t, std::shared_ptr<SnapshotCallback>> subscribers;

    std::mutex affinity_mutex;
    std::unordered_map<std::string, uint64_t> affinity_rules;
    std::unordered_map<uint32_t, uint64_t> applied_affinity_by_pid;

    std::atomic<bool> running{false};
    std::atomic<bool> wake_now{false};
    std::atomic<UpdateSpeed> speed{UpdateSpeed::Normal};
    std::atomic<uint32_t> active_mask{static_cast<uint32_t>(SampleMask::All)};
    std::mutex wake_mutex;
    std::condition_variable wake_cv;
    std::thread worker;

    uint32_t last_bios_time_ms = 0;
    uint64_t sru_creation_ft = 0;

    static uint32_t query_last_bios_time_ms() noexcept {
        DWORD val = 0;
        return win::read_reg_dword(
                   HKEY_LOCAL_MACHINE,
                   L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                   L"FwPOSTTime", val)
                   ? static_cast<uint32_t>(val)
                   : 0;
    }

    static uint64_t query_srudb_creation_ft() noexcept {
        wchar_t win_dir[MAX_PATH]{};
        if (::GetWindowsDirectoryW(win_dir, MAX_PATH) > 0) {
            std::wstring sru_path = std::wstring(win_dir) + L"\\System32\\sru\\SRUDB.dat";
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (::GetFileAttributesExW(sru_path.c_str(), GetFileExInfoStandard, &fad)) {
                ULARGE_INTEGER uli{};
                uli.LowPart = fad.ftCreationTime.dwLowDateTime;
                uli.HighPart = fad.ftCreationTime.dwHighDateTime;
                return uli.QuadPart;
            }
        }
        return 0;
    }

    static std::string format_since_date(uint64_t ft_utc) {
        SYSTEMTIME st{};
        if (ft_utc > 0) {
            FILETIME ft{};
            ft.dwLowDateTime = static_cast<DWORD>(ft_utc & 0xFFFFFFFFULL);
            ft.dwHighDateTime = static_cast<DWORD>(ft_utc >> 32);
            FILETIME local_ft{};
            if (::FileTimeToLocalFileTime(&ft, &local_ft)) {
                ::FileTimeToSystemTime(&local_ft, &st);
            }
        }
        if (st.wYear < 2000) {
            ::GetLocalTime(&st);
        }
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%04u/%02u/%02u", st.wYear, st.wMonth, st.wDay);
        return buf;
    }

    Impl() {
        elevated = win::is_process_elevated();
        if (elevated) {
            win::enable_debug_privilege();
        }
        last_bios_time_ms = query_last_bios_time_ms();
        sru_creation_ft = query_srudb_creation_ft();
        app_history_collector.set_on_ready_callback([this]() {
            if (has_flag(static_cast<SampleMask>(active_mask.load(std::memory_order_relaxed)),
                         SampleMask::AppHistory)) {
                wake_now.store(true, std::memory_order_release);
                wake_cv.notify_all();
            }
        });
    }

    void notify_wake() {
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            wake_now.store(true, std::memory_order_release);
        }
        wake_cv.notify_all();
    }

    ~Impl() {
        stop_worker();
        perf_collector.reset();
        app_history_collector.stop();
        net_monitor.stop();
    }

    bool start_network_monitor() {
        std::lock_guard<std::mutex> lock(sample_mutex);
        return net_monitor.is_active() || (elevated && net_monitor.start());
    }

    SnapshotPtr do_sample(SampleMask mask, bool fast_initial = false) {
        if (static_cast<uint32_t>(mask) == 0) {
            std::lock_guard<std::mutex> lock(snapshot_mutex);
            return latest;
        }
        std::unique_lock<std::mutex> lock(sample_mutex);

        const uint64_t now_ms = win::now_monotonic_ms();
        const double dt_sec = (last_sample_ms > 0 && now_ms > last_sample_ms)
                                  ? (static_cast<double>(now_ms - last_sample_ms) / 1000.0)
                                  : 0.0;

        auto snap = std::make_shared<SystemSnapshot>();
        snap->sequence_id = ++sequence_id;
        snap->timestamp_ms = now_ms;
        sample_times_ms.push(now_ms);
        snap->sample_times_ms = sample_times_ms;
        snap->sample_interval_sec = dt_sec;
        snap->is_elevated = elevated;
        snap->last_bios_time_ms = last_bios_time_ms;
        const uint64_t eff_since_ft = std::max(sru_creation_ft, app_history_collector.effective_reset_time_ft());
        snap->app_history_since_date = format_since_date(eff_since_ft);

        const bool want_procs = has_flag(mask, SampleMask::Processes) ||
                                has_flag(mask, SampleMask::Users) ||
                                has_flag(mask, SampleMask::AppHistory) ||
                                has_flag(mask, SampleMask::Connections);

        auto net_rates = net_monitor.is_active() ? net_monitor.sample_rates(dt_sec)
                                                 : std::unordered_map<uint32_t, ProcessNetworkRate>{};

        if (want_procs) {
            process_collector.collect(
                cached_procs, cached_groups, nullptr,
                net_rates.empty() ? nullptr : &net_rates,
                fast_initial);

            // Auto-apply persistent CPU affinity rules to newly started / restarted processes
            std::unordered_map<std::string, uint64_t> rules_copy;
            {
                std::lock_guard<std::mutex> lk(affinity_mutex);
                rules_copy = affinity_rules;
            }
            if (!rules_copy.empty()) {
                std::unordered_set<uint32_t> alive_pids;
                alive_pids.reserve(cached_procs.size());
                for (const auto& p : cached_procs) {
                    if (p.pid > 4) alive_pids.insert(p.pid);
                }
                for (auto it = applied_affinity_by_pid.begin(); it != applied_affinity_by_pid.end();) {
                    if (alive_pids.count(it->first) == 0) it = applied_affinity_by_pid.erase(it);
                    else ++it;
                }
                for (const auto& p : cached_procs) {
                    if (p.pid <= 4 || p.name.empty()) continue;
                    auto rit = rules_copy.find(win::to_lower_ascii(p.name));
                    if (rit == rules_copy.end() || rit->second == 0) continue;
                    auto ait = applied_affinity_by_pid.find(p.pid);
                    if (ait != applied_affinity_by_pid.end() && ait->second == rit->second) continue;
                    (void)ProcessController::set_affinity(p.pid, rit->second);
                    applied_affinity_by_pid[p.pid] = rit->second;
                }
            } else if (!applied_affinity_by_pid.empty()) {
                applied_affinity_by_pid.clear();
            }
        }

        uint32_t total_threads = 0;
        uint32_t total_handles = 0;
        for (const auto& p : cached_procs) {
            total_threads += p.thread_count;
            total_handles += p.handle_count;
        }

        if (!perf_collector) {
            perf_collector = std::make_unique<PerformanceCollector>();
            perf_collector->start_hardware_init_async([this]() {
                notify_wake();
            });
        }

        std::unordered_map<uint32_t, ProcessGpuUsage> gpu_by_pid;
        if (fast_initial && !perf_collector->is_hardware_ready()) {
            // Ultra-fast Tick 1 (< 2ms): publish processes + CPU + memory + network immediately
            // while 3-way parallel hardware discovery (disks, GPUs, EMI, battery, WLAN) completes in background.
            perf_collector->collect_fast_initial(
                cached_perf,
                static_cast<uint32_t>(cached_procs.size()),
                total_threads,
                total_handles);
        } else {
            std::vector<uint32_t> known_pids;
            if (!cached_procs.empty()) {
                known_pids.reserve(cached_procs.size());
                for (const auto& p : cached_procs) {
                    if (p.pid > 4) {
                        known_pids.push_back(p.pid);
                    }
                }
            }
            perf_collector->collect(
                cached_perf,
                static_cast<uint32_t>(cached_procs.size()),
                total_threads,
                total_handles,
                gpu_by_pid,
                known_pids.empty() ? nullptr : &known_pids);
        }

        if (want_procs) {
            if (!gpu_by_pid.empty()) {
                for (auto& p : cached_procs) {
                    auto it = gpu_by_pid.find(p.pid);
                    if (it != gpu_by_pid.end()) {
                        p.gpu_percent = it->second.gpu_percent;
                        p.gpu_dedicated_bytes = it->second.dedicated_bytes;
                        p.gpu_shared_bytes = it->second.shared_bytes;
                        p.gpu_engine = it->second.top_engine;
                    }
                }
            }
            // Recomputes power_usage / power_usage_trend for all processes (including CPU-only ones).
            process_collector.update_power_trends(cached_procs);
            cached_groups = ProcessCollector::build_process_groups(cached_procs);
            ProcessCollector::append_system_pseudo_groups(
                cached_groups, process_collector.last_dpc_isr_cpu_percent());
        }

        if (want_procs) {
            // Users page disk column: real disk bytes from ETW DiskIo (pipes and sockets
            // excluded), the same thing Task Manager shows. Without ETW, keep the I/O counters.
            const bool disk_etw = net_monitor.is_active();
            for (auto& p : cached_procs) {
                if (!disk_etw) {
                    p.disk_io_bytes_per_sec = p.disk_total_bytes_per_sec;
                    continue;
                }
                auto it = net_rates.find(p.pid);
                p.disk_io_bytes_per_sec = (it != net_rates.end()) ? it->second.disk_bytes_per_sec : 0.0;
            }
        }

        if (has_flag(mask, SampleMask::AppHistory)) {
            app_history_collector.collect(cached_procs, dt_sec, cached_app_history);
        } else if (!cached_app_history.empty()) {
            cached_app_history.clear();
            cached_app_history.shrink_to_fit();
        }

        if (has_flag(mask, SampleMask::Startup)) {
            if (startup_dirty.exchange(false, std::memory_order_acq_rel) ||
                cached_startup.empty() ||
                (now_ms - last_startup_refresh_ms) >= 5000) {
                startup_collector.collect(cached_startup);
                last_startup_refresh_ms = now_ms;
            }
        } else if (!cached_startup.empty()) {
            cached_startup.clear();
            cached_startup.shrink_to_fit();
        }

        if (has_flag(mask, SampleMask::Users)) {
            user_collector.collect(cached_procs, cached_users);
        } else if (!cached_users.empty()) {
            cached_users.clear();
            cached_users.shrink_to_fit();
        }

        const bool need_services =
            has_flag(mask, SampleMask::Services) ||
            (has_flag(mask, SampleMask::Processes) && !fast_initial);
        const uint64_t svc_interval_ms = has_flag(mask, SampleMask::Services) ? 2000 : 3000;
        if (need_services) {
            if (cached_services.empty() || (now_ms - last_services_refresh_ms) >= svc_interval_ms) {
                service_collector.collect(cached_services);
                last_services_refresh_ms = now_ms;
            }
        } else if (!cached_services.empty()) {
            cached_services.clear();
            cached_services.shrink_to_fit();
        }

        if (has_flag(mask, SampleMask::Connections)) {
            connection_collector.collect(cached_procs, cached_connections);
        } else if (!cached_connections.empty()) {
            cached_connections.clear();
            cached_connections.shrink_to_fit();
        }

        snap->processes = cached_procs;
        snap->process_groups = cached_groups;
        snap->performance = cached_perf;
        snap->app_history = cached_app_history;
        snap->srum_loaded = app_history_collector.is_srum_loaded();
        snap->srum_status = app_history_collector.srum_status();
        snap->startup_apps = cached_startup;
        snap->users = cached_users;
        snap->services = cached_services;
        snap->connections = cached_connections;

        last_sample_ms = now_ms;

        SnapshotPtr immutable = snap;
        {
            std::lock_guard<std::mutex> slock(snapshot_mutex);
            latest = immutable;
        }

        std::vector<std::weak_ptr<SnapshotCallback>> cbs;
        {
            std::lock_guard<std::mutex> clock(sub_mutex);
            cbs.reserve(subscribers.size());
            for (const auto& [tok, fn] : subscribers) {
                cbs.emplace_back(fn);
            }
        }
        // A single publisher drains the FIFO in sequence order. A concurrent or
        // reentrant sample enqueues its notification without blocking a callback.
        if (!cbs.empty()) {
            // Never block a nested sample on its own dispatcher. Under sustained
            // overload evict the oldest waiting snapshot, preserving FIFO order.
            if (notifications.size() == kMaxPendingNotifications) notifications.pop_front();
            notifications.push_back({immutable, std::move(cbs)});
        }
        if (notifying) return immutable;
        notifying = true;
        while (!notifications.empty()) {
            {
                auto pending = std::move(notifications.front());
                notifications.pop_front();
                lock.unlock();
                for (const auto& weak : pending.callbacks) {
                    if (auto fn = weak.lock()) (*fn)(pending.snapshot);
                }
            } // Destroy captured user objects outside the sampling lock as well.
            lock.lock();
        }
        notifying = false;

        return immutable;
    }

    void start_worker(UpdateSpeed s) {
        speed.store(s, std::memory_order_relaxed);
        bool expected = false;
        if (!running.compare_exchange_strong(expected, true)) {
            notify_wake();
            return;
        }
        worker = std::thread([this]() {
            bool first_tick = true;
            while (running.load(std::memory_order_acquire)) {
                // Static tray mode has no consumers. Only a mask change or stop
                // should wake us, even when hardware initialization finishes.
                auto mask = static_cast<SampleMask>(active_mask.load(std::memory_order_relaxed));
                if (static_cast<uint32_t>(mask) == 0) {
                    std::unique_lock<std::mutex> lk(wake_mutex);
                    wake_cv.wait(lk, [this]() {
                        return !running.load() || active_mask.load() != 0;
                    });
                    wake_now.store(false);
                    continue;
                }
                UpdateSpeed cur_speed = speed.load(std::memory_order_relaxed);
                if (cur_speed != UpdateSpeed::Paused || first_tick) {
                    do_sample(mask, first_tick);
                }

                if (first_tick) {
                    first_tick = false;
                    // Start ETW network monitor and pre-warm App History asynchronously after Tick 1 has already published!
                    start_network_monitor();
                    app_history_collector.prewarm_async();
                    // Follow up quickly (120ms max, or immediately when async hardware init finishes)
                    // so Tick 2 enriches display names, Disks/GPUs/Battery, & real CPU % deltas.
                    std::unique_lock<std::mutex> lk(wake_mutex);
                    wake_cv.wait_for(lk, std::chrono::milliseconds(120), [this]() {
                        return !running.load(std::memory_order_acquire) || wake_now.exchange(false, std::memory_order_acq_rel);
                    });
                    continue;
                }

                uint32_t wait_ms = update_speed_ms(speed.load(std::memory_order_relaxed));
                if (wait_ms == 0) wait_ms = 250;
                std::unique_lock<std::mutex> lk(wake_mutex);
                wake_cv.wait_for(lk, std::chrono::milliseconds(wait_ms), [this]() {
                    return !running.load(std::memory_order_acquire) || wake_now.exchange(false, std::memory_order_acq_rel);
                });
            }
        });
    }

    void stop_worker() {
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            running.store(false, std::memory_order_release);
        }
        wake_cv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
    }
};

TaskManagerEngine::TaskManagerEngine() : impl_(std::make_unique<Impl>()) {}
TaskManagerEngine::~TaskManagerEngine() = default;

SnapshotPtr TaskManagerEngine::sample_once(SampleMask mask) {
    return impl_->do_sample(mask);
}

void TaskManagerEngine::start(UpdateSpeed speed) {
    impl_->start_worker(speed);
}

void TaskManagerEngine::stop() {
    impl_->stop_worker();
}

bool TaskManagerEngine::is_running() const noexcept {
    return impl_->running.load(std::memory_order_acquire);
}

void TaskManagerEngine::set_update_speed(UpdateSpeed speed) {
    impl_->speed.store(speed, std::memory_order_relaxed);
    impl_->notify_wake();
}

UpdateSpeed TaskManagerEngine::update_speed() const noexcept {
    return impl_->speed.load(std::memory_order_relaxed);
}

void TaskManagerEngine::set_active_mask(SampleMask mask) noexcept {
    const uint32_t next = static_cast<uint32_t>(mask);
    const uint32_t prev = impl_->active_mask.exchange(next, std::memory_order_relaxed);
    if (prev == next) return;
    // Only wake early when leaving tray idle (prev == 0) or activating an on-demand subsystem.
    // Performance & Processes are already sampled on every periodic tick, so switching between
    // them must NOT interrupt the steady sampling cadence (which causes chart jump/stall).
    constexpr uint32_t kOnDemandMask =
        static_cast<uint32_t>(SampleMask::AppHistory) |
        static_cast<uint32_t>(SampleMask::Startup) |
        static_cast<uint32_t>(SampleMask::Users) |
        static_cast<uint32_t>(SampleMask::Services) |
        static_cast<uint32_t>(SampleMask::Connections);
    const uint32_t newly_enabled_on_demand = (next & ~prev) & kOnDemandMask;
    if (prev == 0 || newly_enabled_on_demand != 0) {
        impl_->notify_wake();
    }
}

SampleMask TaskManagerEngine::active_mask() const noexcept {
    return static_cast<SampleMask>(impl_->active_mask.load(std::memory_order_relaxed));
}

SnapshotPtr TaskManagerEngine::latest_snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->snapshot_mutex);
    return impl_->latest;
}

IconCache& TaskManagerEngine::icon_cache() noexcept {
    return impl_->icons;
}

BinarySignatureCache& TaskManagerEngine::signature_cache() noexcept {
    return impl_->signatures;
}

bool TaskManagerEngine::start_network_monitor() {
    return impl_->start_network_monitor();
}

bool TaskManagerEngine::is_network_etw_active() const noexcept {
    return impl_->net_monitor.is_active();
}

uint64_t TaskManagerEngine::subscribe(SnapshotCallback cb) {
    if (!cb) return 0;
    auto fn = std::make_shared<SnapshotCallback>(std::move(cb));
    std::lock_guard<std::mutex> lock(impl_->sub_mutex);
    uint64_t tok = impl_->next_sub_token++;
    impl_->subscribers.emplace(tok, std::move(fn));
    return tok;
}

void TaskManagerEngine::unsubscribe(uint64_t token) {
    // Captures may themselves call the engine as they are destroyed.
    std::shared_ptr<SnapshotCallback> removed;
    {
        std::lock_guard<std::mutex> lock(impl_->sub_mutex);
        auto it = impl_->subscribers.find(token);
        if (it == impl_->subscribers.end()) return;
        removed = std::move(it->second);
        impl_->subscribers.erase(it);
    }
}

void TaskManagerEngine::reset_app_history() {
    {
        std::lock_guard<std::mutex> lock(impl_->sample_mutex);
        impl_->app_history_collector.reset_history();
        for (auto& e : impl_->cached_app_history) {
            e.cpu_time_ms = 0;
            e.network_bytes = 0;
            e.metered_network_bytes = 0;
            e.tile_updates_bytes = 0;
        }
    }
    impl_->notify_wake();
}

void TaskManagerEngine::set_app_history_reset_time_ft(uint64_t reset_ft) {
    impl_->app_history_collector.set_reset_time_ft(reset_ft);
}

uint64_t TaskManagerEngine::app_history_reset_time_ft() const noexcept {
    return impl_->app_history_collector.reset_time_ft();
}

void TaskManagerEngine::invalidate_startup_cache() {
    impl_->startup_dirty.store(true, std::memory_order_release);
    impl_->notify_wake();
}

void TaskManagerEngine::set_affinity_rules(std::unordered_map<std::string, uint64_t> rules) {
    {
        std::lock_guard<std::mutex> lk(impl_->affinity_mutex);
        impl_->affinity_rules = std::move(rules);
    }
    impl_->notify_wake();
}

} // namespace ktm
