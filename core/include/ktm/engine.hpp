#pragma once

#include "ktm/connection_collector.hpp"
#include "ktm/controllers.hpp"
#include "ktm/icon_cache.hpp"
#include "ktm/models.hpp"
#include "ktm/query.hpp"
#include "ktm/signature_cache.hpp"
#include "ktm/types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace ktm {

using SnapshotPtr = std::shared_ptr<const SystemSnapshot>;
using SnapshotCallback = std::function<void(const SnapshotPtr&)>;

class TaskManagerEngine {
public:
    TaskManagerEngine();
    ~TaskManagerEngine();

    TaskManagerEngine(const TaskManagerEngine&) = delete;
    TaskManagerEngine& operator=(const TaskManagerEngine&) = delete;

    // Deterministic single-tick sampling (supports SampleMask for fast tab-focused refresh)
    // An empty mask reuses the latest snapshot (possibly null) without publishing.
    SnapshotPtr sample_once(SampleMask mask = SampleMask::All);

    // Background periodic sampling loop
    void start(UpdateSpeed speed = UpdateSpeed::Normal);
    void stop();
    [[nodiscard]] bool is_running() const noexcept;

    void set_update_speed(UpdateSpeed speed);
    [[nodiscard]] UpdateSpeed update_speed() const noexcept;

    // Sets which subsystems are sampled on every periodic tick (UI sets based on active tab)
    void set_active_mask(SampleMask mask) noexcept;
    [[nodiscard]] SampleMask active_mask() const noexcept;

    // Thread-safe latest immutable snapshot
    [[nodiscard]] SnapshotPtr latest_snapshot() const;

    // Shared icon cache for Processes / Startup / Window RGBA bitmaps
    [[nodiscard]] IconCache& icon_cache() noexcept;

    // Shared async PE binary signature cache (embedded Authenticode + Windows Catalog)
    [[nodiscard]] BinarySignatureCache& signature_cache() noexcept;

    // Start ETW before a pair of synchronous samples. False means rates are unavailable.
    [[nodiscard]] bool start_network_monitor();

    // Whether ETW per-process network tracking is active (requires admin)
    [[nodiscard]] bool is_network_etw_active() const noexcept;

    // Subscribers run in publication order, outside engine locks. Concurrent
    // or nested samples can return before their queued callbacks run. During
    // overload, only the eight newest queued snapshots are retained.
    // Unsubscribe cancels queued calls, but does not wait for an in-flight call.
    uint64_t subscribe(SnapshotCallback cb);
    void unsubscribe(uint64_t token);

    // Reset accumulated App History counters and persist reset timestamp
    void reset_app_history();
    void set_app_history_reset_time_ft(uint64_t reset_ft);
    [[nodiscard]] uint64_t app_history_reset_time_ft() const noexcept;

    // Force immediate refresh of startup entries on the next tick
    void invalidate_startup_cache();

    // Persistent CPU affinity rules (lower-case process name -> affinity mask)
    void set_affinity_rules(std::unordered_map<std::string, uint64_t> rules);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
