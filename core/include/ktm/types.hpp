#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ktm {

enum class ErrorCode : uint32_t {
    Ok = 0,
    AccessDenied,
    NotFound,
    InvalidArgument,
    NotSupported,
    SystemError,
    Timeout,
    AlreadyExists,
    InvalidState
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    uint32_t win32_error = 0;
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return Status{}; }
    static Status error(ErrorCode c, uint32_t win32_err = 0, std::string msg = {}) {
        return Status{c, win32_err, std::move(msg)};
    }
};

template <typename T>
struct Result {
    Status status;
    T value{};

    [[nodiscard]] bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    static Result<T> success(T v) {
        return Result<T>{Status::success(), std::move(v)};
    }
    static Result<T> error(ErrorCode c, uint32_t win32_err = 0, std::string msg = {}) {
        return Result<T>{Status::error(c, win32_err, std::move(msg)), T{}};
    }
};

// Fixed-capacity zero-heap ring buffer for performance history sampling
template <typename T, std::size_t Capacity = 60>
class RingBuffer {
public:
    static constexpr std::size_t kCapacity = Capacity;

    void clear() noexcept {
        head_ = 0;
        size_ = 0;
    }

    void push(const T& v) noexcept {
        data_[head_] = v;
        head_ = (head_ + 1) % Capacity;
        if (size_ < Capacity) {
            ++size_;
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

    // Index 0 = oldest, size()-1 = newest
    [[nodiscard]] const T& operator[](std::size_t idx) const noexcept {
        const std::size_t start = (size_ == Capacity) ? head_ : 0;
        return data_[(start + idx) % Capacity];
    }

    [[nodiscard]] const T& latest() const noexcept {
        const std::size_t pos = (head_ == 0) ? (Capacity - 1) : (head_ - 1);
        return data_[pos];
    }

    [[nodiscard]] std::vector<T> to_vector() const {
        std::vector<T> out;
        out.reserve(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            out.push_back((*this)[i]);
        }
        return out;
    }

    // 返回最新 n 个采样点（不足 n 个时返回全部），调用方按需左侧补零。
    [[nodiscard]] std::vector<T> last_n(std::size_t n) const {
        std::vector<T> out;
        const std::size_t take = (n < size_) ? n : size_;
        out.reserve(take);
        for (std::size_t i = size_ - take; i < size_; ++i) {
            out.push_back((*this)[i]);
        }
        return out;
    }

private:
    std::array<T, Capacity> data_{};
    std::size_t head_ = 0;
    std::size_t size_ = 0;
};

// Lazy-growing, chunked copy-on-write ring buffer for large performance histories.
// Snapshots share immutable older chunks via shared_ptr, and push() only COWs the active tail chunk.
template <typename T, std::size_t MaxCapacity, std::size_t ChunkSize = 64>
class SharedRingBuffer {
    static_assert(MaxCapacity > 0, "MaxCapacity must be > 0");
    static_assert(ChunkSize > 0, "ChunkSize must be > 0");
    using Chunk = std::array<T, ChunkSize>;

public:
    static constexpr std::size_t kCapacity = MaxCapacity;
    static constexpr std::size_t kChunkSize = ChunkSize;

    void clear() noexcept {
        chunks_.clear();
        head_offset_ = 0;
        size_ = 0;
    }

    void push(const T& v) {
        const std::size_t logical_end = head_offset_ + size_;
        const std::size_t chunk_idx = logical_end / ChunkSize;
        const std::size_t elem_idx = logical_end % ChunkSize;
        if (chunk_idx >= chunks_.size()) {
            chunks_.push_back(std::make_shared<Chunk>());
        } else if (chunks_[chunk_idx].use_count() > 1) {
            chunks_[chunk_idx] = std::make_shared<Chunk>(*chunks_[chunk_idx]);
        }
        (*chunks_[chunk_idx])[elem_idx] = v;
        if (size_ < MaxCapacity) {
            ++size_;
        } else {
            ++head_offset_;
            if (head_offset_ == ChunkSize) {
                chunks_.erase(chunks_.begin());
                head_offset_ = 0;
            }
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return MaxCapacity; }

    // Index 0 = oldest, size()-1 = newest
    [[nodiscard]] const T& operator[](std::size_t idx) const noexcept {
        const std::size_t pos = head_offset_ + idx;
        return (*chunks_[pos / ChunkSize])[pos % ChunkSize];
    }

    [[nodiscard]] const T& latest() const noexcept {
        if (size_ == 0) {
            static const T kZero{};
            return kZero;
        }
        return (*this)[size_ - 1];
    }

    [[nodiscard]] std::vector<T> to_vector() const {
        std::vector<T> out;
        out.reserve(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            out.push_back((*this)[i]);
        }
        return out;
    }

    // 返回最新 n 个采样点（不足 n 个时返回全部），调用方按需左侧补零。
    [[nodiscard]] std::vector<T> last_n(std::size_t n) const {
        std::vector<T> out;
        const std::size_t take = (n < size_) ? n : size_;
        out.reserve(take);
        for (std::size_t i = size_ - take; i < size_; ++i) {
            out.push_back((*this)[i]);
        }
        return out;
    }

private:
    std::vector<std::shared_ptr<Chunk>> chunks_;
    std::size_t head_offset_ = 0;
    std::size_t size_ = 0;
};

enum class UpdateSpeed : uint8_t {
    High = 0,    // 500 ms
    Normal = 1,  // 1000 ms
    Low = 2,     // 2000 ms
    Paused = 3
};

[[nodiscard]] inline uint32_t update_speed_ms(UpdateSpeed speed) noexcept {
    switch (speed) {
        case UpdateSpeed::High: return 500;
        case UpdateSpeed::Normal: return 1000;
        case UpdateSpeed::Low: return 2000;
        case UpdateSpeed::Paused: return 0;
    }
    return 1000;
}

enum class ProcessCategory : uint8_t {
    App = 0,
    Background = 1,
    Windows = 2
};

enum class ProcessStatus : uint8_t {
    Running = 0,
    Suspended = 1,
    NotResponding = 2
};

enum class ProcessPriority : uint8_t {
    Idle = 0,
    BelowNormal = 1,
    Normal = 2,
    AboveNormal = 3,
    High = 4,
    Realtime = 5,
    Unknown = 255
};

enum class ProcessIoPriority : uint8_t {
    VeryLow = 0,
    Low = 1,
    Normal = 2,
    High = 3,
    Unknown = 255
};

enum class ProcessArchitecture : uint8_t {
    Unknown = 0,
    X86,
    X64,
    Arm64
};

enum class DiskMediaType : uint8_t {
    Unknown = 0,
    HDD,
    SSD,
    NVMe,
    Removable,
    RemovableUSB,
    RemovableSD,
    RemovableMMC,
    Virtual
};

enum class ServiceState : uint8_t {
    Unknown = 0,
    Stopped,
    StartPending,
    StopPending,
    Running,
    ContinuePending,
    PausePending,
    Paused
};

enum class StartupSource : uint8_t {
    RegistryCurrentUser = 0,
    RegistryLocalMachine,
    RegistryLocalMachineWow64,
    StartupFolderCurrentUser,
    StartupFolderCommon,
    PackagedApp,
    RegistryCurrentUserRunOnce,
    RegistryLocalMachineRunOnce,
    RegistryLocalMachineWow64RunOnce,
    PolicyRunCurrentUser,
    PolicyRunLocalMachine,
    ScheduledTask,
    AutoStartService,
    BootDriver,
    Winlogon,
    ImageFileExecution,
    AppInitDll,
    BootExecute
};

enum class StartupCategory : uint8_t {
    All = 0,
    Logon,
    Packaged,
    ScheduledTasks,
    Services,
    Drivers,
    System
};

[[nodiscard]] inline StartupCategory startup_category_of(StartupSource s) noexcept {
    switch (s) {
        case StartupSource::RegistryCurrentUser:
        case StartupSource::RegistryLocalMachine:
        case StartupSource::RegistryLocalMachineWow64:
        case StartupSource::RegistryCurrentUserRunOnce:
        case StartupSource::RegistryLocalMachineRunOnce:
        case StartupSource::RegistryLocalMachineWow64RunOnce:
        case StartupSource::PolicyRunCurrentUser:
        case StartupSource::PolicyRunLocalMachine:
        case StartupSource::StartupFolderCurrentUser:
        case StartupSource::StartupFolderCommon:
            return StartupCategory::Logon;
        case StartupSource::PackagedApp:
            return StartupCategory::Packaged;
        case StartupSource::ScheduledTask:
            return StartupCategory::ScheduledTasks;
        case StartupSource::AutoStartService:
            return StartupCategory::Services;
        case StartupSource::BootDriver:
            return StartupCategory::Drivers;
        case StartupSource::Winlogon:
        case StartupSource::ImageFileExecution:
        case StartupSource::AppInitDll:
        case StartupSource::BootExecute:
            return StartupCategory::System;
    }
    return StartupCategory::Logon;
}

enum class StartupImpact : uint8_t {
    NotMeasured = 0,
    None,
    Low,
    Medium,
    High
};

enum class UserSessionState : uint8_t {
    Active = 0,
    Connected,
    Disconnected,
    Idle,
    Unknown
};

enum class PowerUsageLevel : uint8_t {
    VeryLow = 0,
    Low,
    Moderate,
    High,
    VeryHigh
};

// Enum values are not a sort order: UI sorting uses an explicit rank
// (Falling < Stable < Rising). Do not compare these values with < / >.
enum class PowerUsageTrend : uint8_t {
    Stable = 0,
    Rising,
    Falling
};

enum class IntegrityLevel : uint8_t {
    Unknown = 0,
    Untrusted,
    Low,
    Medium,
    High,
    System
};

enum class ServiceStartupType : uint8_t {
    Automatic = 0,
    AutomaticDelayed,
    Manual,
    Disabled,
    Unknown
};

enum class SampleMask : uint32_t {
    Processes   = 1u << 0,
    Performance = 1u << 1,
    AppHistory  = 1u << 2,
    Startup     = 1u << 3,
    Users       = 1u << 4,
    Services    = 1u << 5,
    Connections = 1u << 6,
    All         = 0xFFFFFFFFu
};

[[nodiscard]] inline SampleMask operator|(SampleMask a, SampleMask b) noexcept {
    return static_cast<SampleMask>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] inline bool has_flag(SampleMask mask, SampleMask flag) noexcept {
    return (static_cast<uint32_t>(mask) & static_cast<uint32_t>(flag)) != 0;
}

} // namespace ktm
