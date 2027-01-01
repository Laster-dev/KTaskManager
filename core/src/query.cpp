#include "ktm/query.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace ktm {

namespace {

inline std::string to_lower_copy(const std::string& s) { return win::to_lower_ascii(s); }

bool contains_ci(const std::string& haystack, const std::string& needle_lower) {
    if (needle_lower.empty()) {
        return true;
    }
    return to_lower_copy(haystack).find(needle_lower) != std::string::npos;
}

bool matches_process(const ProcessInfo& p, const std::string& needle_lower) {
    if (needle_lower.empty()) {
        return true;
    }
    if (contains_ci(p.name, needle_lower) ||
        contains_ci(p.display_name, needle_lower) ||
        contains_ci(p.work_unit_title, needle_lower) ||
        contains_ci(p.publisher, needle_lower) ||
        contains_ci(p.image_path, needle_lower) ||
        contains_ci(p.command_line, needle_lower) ||
        contains_ci(p.user_name, needle_lower)) {
        return true;
    }
    for (const auto& w : p.windows) {
        if (contains_ci(w.title, needle_lower)) {
            return true;
        }
    }
    char pid_buf[32]{};
    std::snprintf(pid_buf, sizeof(pid_buf), "%u", p.pid);
    return std::string(pid_buf).find(needle_lower) != std::string::npos;
}

} // namespace

std::vector<const ProcessInfo*> SnapshotQuery::query_processes(
    const SystemSnapshot& snapshot,
    ProcessSortColumn sort_by,
    const QueryOptions& options) {
    std::vector<const ProcessInfo*> out;
    out.reserve(snapshot.processes.size());

    const std::string needle = to_lower_copy(options.search_text);
    for (const auto& p : snapshot.processes) {
        if (matches_process(p, needle)) {
            out.push_back(&p);
        }
    }

    auto cmp = [&](const ProcessInfo* a, const ProcessInfo* b) -> bool {
        int order = 0;
        switch (sort_by) {
            case ProcessSortColumn::Name: {
                order = win::compare_strings_native(a->name, b->name);
                break;
            }
            case ProcessSortColumn::Pid:
                order = (a->pid < b->pid) ? -1 : ((a->pid > b->pid) ? 1 : 0);
                break;
            case ProcessSortColumn::Status:
                order = (static_cast<int>(a->status) < static_cast<int>(b->status))
                            ? -1
                            : ((static_cast<int>(a->status) > static_cast<int>(b->status)) ? 1 : 0);
                break;
            case ProcessSortColumn::UserName: {
                order = win::compare_strings_native(a->user_name, b->user_name);
                break;
            }
            case ProcessSortColumn::Cpu: {
                const double ca = std::isnan(a->cpu_percent) ? -1.0 : a->cpu_percent;
                const double cb = std::isnan(b->cpu_percent) ? -1.0 : b->cpu_percent;
                order = (ca < cb) ? -1 : ((ca > cb) ? 1 : 0);
                break;
            }
            case ProcessSortColumn::Memory:
                order = (a->private_working_set_bytes < b->private_working_set_bytes)
                            ? -1
                            : ((a->private_working_set_bytes > b->private_working_set_bytes) ? 1 : 0);
                break;
            case ProcessSortColumn::Disk:
                order = (a->disk_total_bytes_per_sec < b->disk_total_bytes_per_sec)
                            ? -1
                            : ((a->disk_total_bytes_per_sec > b->disk_total_bytes_per_sec) ? 1 : 0);
                break;
            case ProcessSortColumn::Network:
                order = (a->network_bytes_per_sec < b->network_bytes_per_sec)
                            ? -1
                            : ((a->network_bytes_per_sec > b->network_bytes_per_sec) ? 1 : 0);
                break;
            case ProcessSortColumn::Gpu: {
                const double ga = std::isnan(a->gpu_percent) ? -1.0 : a->gpu_percent;
                const double gb = std::isnan(b->gpu_percent) ? -1.0 : b->gpu_percent;
                order = (ga < gb) ? -1 : ((ga > gb) ? 1 : 0);
                break;
            }
            case ProcessSortColumn::Threads:
                order = (a->thread_count < b->thread_count) ? -1 : ((a->thread_count > b->thread_count) ? 1 : 0);
                break;
            case ProcessSortColumn::Handles:
                order = (a->handle_count < b->handle_count) ? -1 : ((a->handle_count > b->handle_count) ? 1 : 0);
                break;
        }
        if (order == 0) {
            return a->pid < b->pid;
        }
        return options.descending ? (order > 0) : (order < 0);
    };

    std::stable_sort(out.begin(), out.end(), cmp);
    return out;
}

std::vector<const ProcessGroup*> SnapshotQuery::query_process_groups(
    const SystemSnapshot& snapshot,
    ProcessSortColumn sort_by,
    const QueryOptions& options,
    bool group_by_category) {
    std::vector<const ProcessGroup*> out;
    out.reserve(snapshot.process_groups.size());

    const std::string needle = to_lower_copy(options.search_text);
    std::unordered_map<uint32_t, const ProcessInfo*> pid_map;
    if (!needle.empty()) {
        pid_map.reserve(snapshot.processes.size());
        for (const auto& p : snapshot.processes) {
            pid_map.emplace(p.pid, &p);
        }
    }

    auto pid_matches = [&](uint32_t pid) -> bool {
        if (auto it = pid_map.find(pid); it != pid_map.end()) {
            return matches_process(*it->second, needle);
        }
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%u", pid);
        return std::string(buf).find(needle) != std::string::npos;
    };

    for (const auto& g : snapshot.process_groups) {
        if (needle.empty() ||
            contains_ci(g.name, needle) ||
            contains_ci(g.group_key, needle) ||
            contains_ci(g.primary_image_path, needle)) {
            out.push_back(&g);
            continue;
        }
        bool matched = (g.primary_pid != 0 && pid_matches(g.primary_pid));
        if (!matched) {
            for (uint32_t pid : g.child_pids) {
                if (pid_matches(pid)) {
                    matched = true;
                    break;
                }
            }
        }
        if (matched) {
            out.push_back(&g);
        }
    }

    std::unordered_map<uint32_t, size_t> running_svc_count_by_pid;
    for (const auto& svc : snapshot.services) {
        if (svc.pid > 4 && svc.state == ServiceState::Running) {
            ++running_svc_count_by_pid[svc.pid];
        }
    }

    auto group_display_count = [&](const ProcessGroup* g) -> size_t {
        if (g->child_pids.size() > 1) {
            return g->child_pids.size();
        }
        if (g->category == ProcessCategory::App && g->primary_pid != 0) {
            if (!pid_map.empty()) {
                if (auto it = pid_map.find(g->primary_pid); it != pid_map.end() && it->second->windows.size() > 1) {
                    return it->second->windows.size();
                }
            } else {
                for (const auto& p : snapshot.processes) {
                    if (p.pid == g->primary_pid) {
                        return (p.windows.size() > 1) ? p.windows.size() : 0;
                    }
                }
            }
        }
        if (g->primary_pid > 4) {
            if (auto sit = running_svc_count_by_pid.find(g->primary_pid); sit != running_svc_count_by_pid.end()) {
                return sit->second;
            }
        }
        return 0;
    };

    auto cmp = [&](const ProcessGroup* a, const ProcessGroup* b) -> bool {
        if (group_by_category && a->category != b->category) {
            return static_cast<uint8_t>(a->category) < static_cast<uint8_t>(b->category);
        }
        int order = 0;
        switch (sort_by) {
            case ProcessSortColumn::Name: {
                order = win::compare_strings_native(a->name, b->name);
                if (order == 0) {
                    const size_t ca = group_display_count(a);
                    const size_t cb = group_display_count(b);
                    order = (ca < cb) ? -1 : ((ca > cb) ? 1 : 0);
                }
                break;
            }
            case ProcessSortColumn::Cpu: {
                const double ca = std::isnan(a->cpu_percent) ? -1.0 : a->cpu_percent;
                const double cb = std::isnan(b->cpu_percent) ? -1.0 : b->cpu_percent;
                order = (ca < cb) ? -1 : ((ca > cb) ? 1 : 0);
                break;
            }
            case ProcessSortColumn::Memory:
                order = (a->memory_bytes < b->memory_bytes) ? -1 : ((a->memory_bytes > b->memory_bytes) ? 1 : 0);
                break;
            case ProcessSortColumn::Disk:
                order = (a->disk_bytes_per_sec < b->disk_bytes_per_sec)
                            ? -1
                            : ((a->disk_bytes_per_sec > b->disk_bytes_per_sec) ? 1 : 0);
                break;
            case ProcessSortColumn::Network:
                order = (a->network_bytes_per_sec < b->network_bytes_per_sec)
                            ? -1
                            : ((a->network_bytes_per_sec > b->network_bytes_per_sec) ? 1 : 0);
                break;
            case ProcessSortColumn::Gpu: {
                const double ga = std::isnan(a->gpu_percent) ? -1.0 : a->gpu_percent;
                const double gb = std::isnan(b->gpu_percent) ? -1.0 : b->gpu_percent;
                order = (ga < gb) ? -1 : ((ga > gb) ? 1 : 0);
                break;
            }
            default: {
                order = win::compare_strings_native(a->name, b->name);
                if (order == 0) {
                    const size_t ca = group_display_count(a);
                    const size_t cb = group_display_count(b);
                    order = (ca < cb) ? -1 : ((ca > cb) ? 1 : 0);
                }
                break;
            }
        }
        if (order == 0) {
            return false; // Exact Win11 TmListSorter::CompareWorker: preserve stable insertion order on tie
        }
        return options.descending ? (order > 0) : (order < 0);
    };

    std::stable_sort(out.begin(), out.end(), cmp);
    return out;
}

std::vector<const ServiceInfo*> SnapshotQuery::query_services(
    const SystemSnapshot& snapshot,
    ServiceSortColumn sort_by,
    const QueryOptions& options) {
    std::vector<const ServiceInfo*> out;
    out.reserve(snapshot.services.size());

    const std::string needle = to_lower_copy(options.search_text);
    for (const auto& s : snapshot.services) {
        if (needle.empty() ||
            contains_ci(s.name, needle) ||
            contains_ci(s.display_name, needle) ||
            contains_ci(s.description, needle) ||
            contains_ci(s.group, needle)) {
            out.push_back(&s);
        }
    }

    auto cmp = [&](const ServiceInfo* a, const ServiceInfo* b) -> bool {
        int order = 0;
        switch (sort_by) {
            case ServiceSortColumn::Name: {
                order = win::compare_strings_native(a->name, b->name);
                break;
            }
            case ServiceSortColumn::Pid:
                order = (a->pid < b->pid) ? -1 : ((a->pid > b->pid) ? 1 : 0);
                break;
            case ServiceSortColumn::Description: {
                order = win::compare_strings_native(a->description, b->description);
                break;
            }
            case ServiceSortColumn::Status:
                order = (static_cast<int>(a->state) < static_cast<int>(b->state))
                            ? -1
                            : ((static_cast<int>(a->state) > static_cast<int>(b->state)) ? 1 : 0);
                break;
            case ServiceSortColumn::StartupType:
                order = (static_cast<int>(a->startup_type) < static_cast<int>(b->startup_type))
                            ? -1
                            : ((static_cast<int>(a->startup_type) > static_cast<int>(b->startup_type)) ? 1 : 0);
                break;
            case ServiceSortColumn::Group: {
                order = win::compare_strings_native(a->group, b->group);
                break;
            }
        }
        if (order == 0) {
            return win::compare_strings_native(a->name, b->name) < 0;
        }
        return options.descending ? (order > 0) : (order < 0);
    };

    std::stable_sort(out.begin(), out.end(), cmp);
    return out;
}

std::vector<const StartupAppInfo*> SnapshotQuery::query_startup_apps(
    const SystemSnapshot& snapshot,
    const std::string& search_text) {
    std::vector<const StartupAppInfo*> out;
    out.reserve(snapshot.startup_apps.size());
    const std::string needle = to_lower_copy(search_text);
    for (const auto& item : snapshot.startup_apps) {
        if (needle.empty() ||
            contains_ci(item.name, needle) ||
            contains_ci(item.publisher, needle) ||
            contains_ci(item.command, needle) ||
            contains_ci(item.target_path, needle) ||
            contains_ci(item.location, needle)) {
            out.push_back(&item);
        }
    }
    return out;
}

const ProcessInfo* SnapshotQuery::find_process_by_pid(const SystemSnapshot& snapshot, uint32_t pid) noexcept {
    for (const auto& p : snapshot.processes) {
        if (p.pid == pid) {
            return &p;
        }
    }
    return nullptr;
}

std::vector<const ServiceInfo*> SnapshotQuery::find_services_by_pid(const SystemSnapshot& snapshot, uint32_t pid) {
    std::vector<const ServiceInfo*> out;
    if (pid == 0) {
        return out;
    }
    for (const auto& s : snapshot.services) {
        if (s.pid == pid) {
            out.push_back(&s);
        }
    }
    return out;
}

} // namespace ktm
