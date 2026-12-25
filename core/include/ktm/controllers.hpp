#pragma once

#include "ktm/models.hpp"
#include "ktm/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ktm {

struct AffinityInfo {
    uint64_t process_mask = 0;
    uint64_t system_mask = 0;
};

class ProcessController {
public:
    static Status terminate_process(uint32_t pid);
    static Status terminate_process_tree(uint32_t pid);
    static Status suspend_process(uint32_t pid);
    static Status resume_process(uint32_t pid);
    static Result<uint32_t> restart_process(uint32_t pid);

    static Status set_priority(uint32_t pid, ProcessPriority priority);
    static Result<ProcessPriority> get_priority(uint32_t pid);

    static Status set_io_priority(uint32_t pid, ProcessIoPriority priority);
    static Result<ProcessIoPriority> get_io_priority(uint32_t pid);

    // Windows MEMORY_PRIORITY_* values: 1=VeryLow, 2=Low, 3=Medium, 4=BelowNormal, 5=Normal
    static Status set_memory_priority(uint32_t pid, uint32_t memory_priority);
    static Result<uint32_t> get_memory_priority(uint32_t pid);

    static Status set_affinity(uint32_t pid, uint64_t affinity_mask);
    static Result<AffinityInfo> get_affinity(uint32_t pid);

    static Status set_efficiency_mode(uint32_t pid, bool enable);
    static Result<bool> get_efficiency_mode(uint32_t pid);
    static Status set_uac_virtualization(uint32_t pid, bool enable);

    static Status create_memory_dump(uint32_t pid, const std::string& output_path, bool full_memory = true);
    static Result<std::vector<ThreadWaitChain>> analyze_wait_chain(uint32_t pid);

    // Window actions (1:1 with Task Manager right-click menu on app windows)
    static Status switch_to_window(uint64_t hwnd);
    static Status bring_to_front(uint64_t hwnd);
    static Status maximize_window(uint64_t hwnd);
    static Status minimize_window(uint64_t hwnd);
    static Status close_window(uint64_t hwnd);

    static Status open_file_location(const std::string& path);
    static Status show_file_properties(const std::string& path);
};

enum class ServiceStartupType : uint8_t {
    Automatic = 0,
    AutomaticDelayed,
    Manual,
    Disabled
};

class ServiceController {
public:
    static Status start_service(const std::string& service_name, uint32_t timeout_ms = 10000);
    static Status stop_service(const std::string& service_name, uint32_t timeout_ms = 10000);
    static Status restart_service(const std::string& service_name, uint32_t timeout_ms = 15000);
    static Status set_startup_type(const std::string& service_name, ServiceStartupType type);
};

class StartupController {
public:
    static Status set_startup_enabled(const StartupAppInfo& item, bool enable);
    static Status delete_startup_entry(const StartupAppInfo& item);
};

class UserController {
public:
    static Status disconnect_session(uint32_t session_id);
    static Status logoff_session(uint32_t session_id);
};

enum class RunPrivilegeLevel : uint8_t {
    Low = 0,              // 低权限 (Low Integrity)
    Standard = 1,         // 标准用户 (Medium)
    Administrator = 2,    // 管理员 (High / Administrator)
    System = 3,           // SYSTEM (预留提权接口)
    TrustedInstaller = 4  // TrustedInstaller (预留提权接口)
};

class SystemController {
public:
    using ElevatedPrivilegeLauncher = Status (*)(
        const std::wstring& file,
        const std::wstring& args,
        RunPrivilegeLevel level);

    static void set_elevated_privilege_launcher(ElevatedPrivilegeLauncher fn) noexcept;
    static Status run_new_task(const std::string& file, const std::string& args, RunPrivilegeLevel privilege);
    static Status run_new_task(const std::string& file, const std::string& args = {}, bool run_as_admin = false);
    static Status open_resource_monitor();
    static Status open_services_mmc();
    static Status search_online(const std::string& query);
    static Status relaunch_as_admin(const std::string& args = {});
    static bool try_launch_via_scheduled_task();
    static Status sync_auto_elevate_scheduled_task(bool enable);
    static bool is_replacing_system_task_manager() noexcept;
    static Status set_replace_system_task_manager(bool enable);
    static bool is_file_lock_context_menu_enabled() noexcept;
    static Status set_file_lock_context_menu_enabled(bool enable);
    static Status open_native_task_manager();
    static std::vector<std::string> get_run_mru_history();
    static void record_run_mru_history(const std::string& command);
    static Result<std::vector<uint32_t>> find_file_locking_pids(const std::string& file_path);

    enum class MemoryPurgeAction : uint8_t {
        PurgeStandbyList = 0,
        PurgePriority0Standby = 1,
        FlushModifiedList = 2,
        EmptyWorkingSets = 3,
        PurgeAll = 4
    };
    struct MemoryPurgeResult {
        Status status;
        uint64_t before_available_bytes = 0;
        uint64_t after_available_bytes = 0;
        uint64_t freed_bytes = 0;
    };
    static MemoryPurgeResult purge_system_memory(MemoryPurgeAction action);

    static Status remove_bluetooth_device(const std::string& mac_address);

    struct PowerPlanInfo {
        std::string guid;
        std::string name;
        bool active = false;
    };
    static std::vector<PowerPlanInfo> list_power_plans();
    static Status set_active_power_plan(const std::string& guid);

    static bool enable_debug_privilege() noexcept;
    static bool is_elevated() noexcept;
};

} // namespace ktm
