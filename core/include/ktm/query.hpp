#pragma once

#include "ktm/models.hpp"

#include <string>
#include <vector>

namespace ktm {

enum class ProcessSortColumn : uint8_t {
    Name = 0,
    Pid,
    Status,
    UserName,
    Cpu,
    Memory,
    Disk,
    Network,
    Gpu,
    Threads,
    Handles
};

enum class ServiceSortColumn : uint8_t {
    Name = 0,
    Pid,
    Description,
    Status,
    StartupType,
    Group
};

struct QueryOptions {
    std::string search_text;
    bool descending = true;
};

class SnapshotQuery {
public:
    static std::vector<const ProcessInfo*> query_processes(
        const SystemSnapshot& snapshot,
        ProcessSortColumn sort_by = ProcessSortColumn::Cpu,
        const QueryOptions& options = {});

    static std::vector<const ProcessGroup*> query_process_groups(
        const SystemSnapshot& snapshot,
        ProcessSortColumn sort_by = ProcessSortColumn::Cpu,
        const QueryOptions& options = {},
        bool group_by_category = true);

    static std::vector<const ServiceInfo*> query_services(
        const SystemSnapshot& snapshot,
        ServiceSortColumn sort_by = ServiceSortColumn::Name,
        const QueryOptions& options = {});

    static std::vector<const StartupAppInfo*> query_startup_apps(
        const SystemSnapshot& snapshot,
        const std::string& search_text = {});

    static const ProcessInfo* find_process_by_pid(const SystemSnapshot& snapshot, uint32_t pid) noexcept;
    static std::vector<const ServiceInfo*> find_services_by_pid(const SystemSnapshot& snapshot, uint32_t pid);
};

} // namespace ktm
