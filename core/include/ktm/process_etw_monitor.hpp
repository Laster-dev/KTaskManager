#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ktm {

enum EtwCategoryMask : uint32_t {
    EtwCat_None         = 0,
    EtwCat_FileIo       = 1u << 0,
    EtwCat_ThreadModule = 1u << 1,
    EtwCat_NetDns       = 1u << 2,
};

struct EtwFileIoAgg {
    std::string path;
    uint64_t read_ops = 0;
    uint64_t write_ops = 0;
    uint64_t other_ops = 0;
    uint64_t read_bytes = 0;
    uint64_t write_bytes = 0;
};

struct EtwFileIoEvent {
    std::string time_str;
    std::string op;
    std::string path;
    uint64_t size_bytes = 0;
};

struct EtwThreadItem {
    uint32_t tid = 0;
    int32_t base_priority = 0;
    uint64_t start_address = 0;
    std::string start_symbol;
    std::string state; // Running / Exited
};

struct EtwModuleItem {
    std::string name;
    std::string path;
    uint64_t base_address = 0;
    uint32_t size_bytes = 0;
    bool loaded_via_etw = false;
};

struct EtwNetFlowItem {
    std::string protocol;
    std::string local_endpoint;
    std::string remote_endpoint;
    std::string state;
    uint64_t send_bytes = 0;
    uint64_t recv_bytes = 0;
    uint64_t packet_count = 0;
};

struct EtwDnsEvent {
    std::string time_str;
    std::string query_name;
    std::string query_type;
    std::string result;
    uint32_t status = 0;
};

struct ProcessEtwSnapshot {
    uint32_t enabled_mask = 0;
    bool kernel_active = false;
    bool user_active = false;
    bool initializing = false;
    bool requires_elevation = false;
    std::string status_message;
    uint64_t total_events = 0;
    uint64_t data_seq = 0;

    std::vector<EtwFileIoAgg> file_aggs;
    std::vector<EtwFileIoEvent> file_events;
    std::vector<EtwThreadItem> threads;
    std::vector<EtwModuleItem> modules;
    std::vector<EtwNetFlowItem> net_flows;
    std::vector<EtwDnsEvent> dns_events;
};

class ProcessEtwMonitor {
public:
    explicit ProcessEtwMonitor(uint32_t pid);
    ~ProcessEtwMonitor();

    ProcessEtwMonitor(const ProcessEtwMonitor&) = delete;
    ProcessEtwMonitor& operator=(const ProcessEtwMonitor&) = delete;

    [[nodiscard]] uint32_t pid() const noexcept;
    void set_enabled_mask(uint32_t mask);
    [[nodiscard]] uint32_t enabled_mask() const noexcept;

    void set_paused(bool paused) noexcept;
    [[nodiscard]] bool is_paused() const noexcept;

    void clear();
    void refresh_threads_and_modules();
    void set_data_ready_callback(std::function<void()> cb);
    [[nodiscard]] ProcessEtwSnapshot snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ktm
