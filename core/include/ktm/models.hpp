#pragma once

#include "ktm/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ktm {

// ==================== Processes & Details ====================

struct WindowInfo {
    uint64_t hwnd = 0;
    std::string title;
    bool is_responding = true;
};

struct ProcessInfo {
    uint32_t pid = 0;
    uint32_t parent_pid = 0;
    uint32_t session_id = 0;
    uint64_t create_time_100ns = 0;

    std::string name;              // e.g. "chrome.exe"
    std::string display_name;      // FileDescription or friendly name
    std::string publisher;         // CompanyName
    std::string image_path;        // Full executable path
    std::string command_line;
    std::string user_name;         // DOMAIN\User or SYSTEM
    std::string package_full_name; // Non-empty for UWP / packaged apps
    std::string aumid;             // ApplicationUserModelId for packaged apps
    std::string work_unit_title;   // Live WorkUnit title from PerfCounter (Edge / WebView2 / Copilot)
    uint32_t work_unit_kind = 0;   // 1..11 WorkUnit kind (maps to Taskmgr.exe icon resources 0x781E..0x7827)

    ProcessCategory category = ProcessCategory::Background;
    ProcessStatus status = ProcessStatus::Running;
    ProcessPriority priority = ProcessPriority::Unknown;
    ProcessArchitecture arch = ProcessArchitecture::Unknown;
    IntegrityLevel integrity = IntegrityLevel::Unknown;
    PowerUsageLevel power_usage = PowerUsageLevel::VeryLow;
    PowerUsageTrend power_usage_trend = PowerUsageTrend::Stable;

    bool has_visible_window = false;
    bool is_elevated = false;
    bool is_uac_virtualized = false;
    bool is_efficiency_mode = false;
    bool is_immersive = false;
    bool is_immersive_broker = false;
    bool is_critical_system = false;
    bool is_windows_os_binary = false;
    bool dep_enabled = false;

    std::vector<WindowInfo> windows;

    // Resource usage (live delta & instant)
    double cpu_percent = 0.0;           // 0.0 - 100.0
    uint64_t cpu_time_100ns = 0;        // Cumulative kernel + user time
    uint64_t cycle_time = 0;
    uint64_t working_set_bytes = 0;
    uint64_t private_working_set_bytes = 0; // Matches Task Manager "Memory" column
    uint64_t peak_working_set_bytes = 0;
    uint64_t commit_bytes = 0;
    uint64_t virtual_size_bytes = 0;
    uint64_t paged_pool_bytes = 0;
    uint64_t non_paged_pool_bytes = 0;
    uint32_t page_fault_count = 0;

    double disk_read_bytes_per_sec = 0.0;
    double disk_write_bytes_per_sec = 0.0;
    double disk_total_bytes_per_sec = 0.0;
    // Real disk throughput from ETW DiskIo (pipes and sockets excluded), like the
    // Task Manager users page. Falls back to disk_total_bytes_per_sec when ETW is off.
    double disk_io_bytes_per_sec = 0.0;
    uint64_t io_read_bytes = 0;
    uint64_t io_write_bytes = 0;
    uint64_t io_other_bytes = 0;
    uint64_t io_read_ops = 0;
    uint64_t io_write_ops = 0;
    uint64_t io_other_ops = 0;

    double network_send_bytes_per_sec = 0.0;
    double network_recv_bytes_per_sec = 0.0;
    double network_bytes_per_sec = 0.0;
    double gpu_percent = 0.0;
    uint64_t gpu_dedicated_bytes = 0;
    uint64_t gpu_shared_bytes = 0;
    std::string gpu_engine;

    uint32_t thread_count = 0;
    uint32_t handle_count = 0;
    uint32_t gdi_object_count = 0;
    uint32_t user_object_count = 0;
    int32_t base_priority = 0;
};

struct ProcessGroup {
    std::string group_key;
    std::string name;
    std::string primary_image_path;
    ProcessCategory category = ProcessCategory::Background;
    uint32_t primary_pid = 0;

    double cpu_percent = 0.0;
    uint64_t memory_bytes = 0;
    double disk_bytes_per_sec = 0.0;
    double network_bytes_per_sec = 0.0;
    double gpu_percent = 0.0;
    std::string gpu_engine;
    PowerUsageLevel power_usage = PowerUsageLevel::VeryLow;
    PowerUsageTrend power_usage_trend = PowerUsageTrend::Stable;
    bool any_suspended = false;
    bool any_not_responding = false;
    bool any_efficiency_mode = false;
    bool all_efficiency_mode = false;

    std::vector<uint32_t> child_pids;
};

// ==================== Performance ====================

// 性能历史曲线容量：覆盖 15 分钟 @ 最快采样（High 0.5s = 1800 点）
inline constexpr std::size_t kPerfHistoryCapacity = 1800;

// 曲线采样时间戳容量：覆盖两页最大 30 分钟 @ 最快采样（High 0.5s = 3600 点）
inline constexpr std::size_t kSampleTimesCapacity = 3600;
using PerfHistory = SharedRingBuffer<float, kPerfHistoryCapacity, 64>;
using SampleTimes = SharedRingBuffer<uint64_t, kSampleTimesCapacity, 64>;

struct CpuPerformance {
    std::string name;
    uint32_t sockets = 1;
    uint32_t physical_cores = 1;
    uint32_t logical_processors = 1;
    uint32_t p_cores = 0;
    uint32_t e_cores = 0;
    bool virtualization_enabled = false;
    bool vbs_enabled = false;
    uint64_t l1_cache_bytes = 0;
    uint64_t l2_cache_bytes = 0;
    uint64_t l3_cache_bytes = 0;
    double base_speed_ghz = 0.0;
    double current_speed_ghz = 0.0;
    double power_watts = -1.0;        // < 0 if unavailable (Windows native EMI RAPL PKG)

    double total_utilization = 0.0;   // 0 - 100
    double kernel_utilization = 0.0;  // 0 - 100
    std::vector<double> per_core_utilization;
    std::vector<uint8_t> logical_is_p_core; // non-empty only on hybrid CPUs (1=P-core, 0=E-core)

    uint32_t process_count = 0;
    uint32_t thread_count = 0;
    uint32_t handle_count = 0;
    uint64_t uptime_seconds = 0;

    PerfHistory total_history;
    PerfHistory kernel_history;
    std::vector<PerfHistory> per_core_history;
    std::vector<PerfHistory> per_core_kernel_history;
};

struct MemoryPerformance {
    uint64_t total_physical_bytes = 0;
    uint64_t in_use_bytes = 0;
    uint64_t available_bytes = 0;
    uint64_t committed_bytes = 0;
    uint64_t commit_limit_bytes = 0;
    uint64_t cached_bytes = 0;
    uint64_t paged_pool_bytes = 0;
    uint64_t non_paged_pool_bytes = 0;
    uint64_t hardware_reserved_bytes = 0;
    uint64_t modified_bytes = 0;
    uint64_t standby_bytes = 0;
    uint64_t free_bytes = 0;

    uint32_t speed_mts = 0;
    uint32_t slots_used = 0;
    uint32_t slots_total = 0;
    std::string form_factor;
    std::string memory_type; // e.g. "DDR4", "DDR5", "LPDDR5"

    double utilization_percent = 0.0;
    PerfHistory history;
};

struct DiskPerformance {
    uint32_t index = 0;
    std::string name;         // e.g. "Disk 0 (C: D:)"
    std::string model;
    std::string drive_letters;
    DiskMediaType media_type = DiskMediaType::Unknown;
    uint8_t bus_type = 0;     // STORAGE_BUS_TYPE 原始值（0=Unknown, 7=USB, 11=SATA, 17=NVMe 等）
    uint64_t capacity_bytes = 0;
    uint64_t formatted_bytes = 0;
    bool is_system_disk = false;
    bool has_page_file = false;

    double active_time_percent = 0.0;
    double avg_response_time_ms = 0.0;
    double read_bytes_per_sec = 0.0;
    double write_bytes_per_sec = 0.0;
    double temperature_c = -1.0; // < 0 if unavailable
    bool smart_healthy = true;

    PerfHistory active_history;
    PerfHistory throughput_history; // KB/s or MB/s
    PerfHistory read_kbps_history;  // KB/s
    PerfHistory write_kbps_history; // KB/s
};

// 与原生任务管理器一致的 “介质 (总线)” 格式标签，如 HDD (SATA)、SSD (NVMe)、USB (USB)
inline std::string disk_media_bus_label(const DiskPerformance& d) {
    const uint8_t b = d.bus_type;
    if (b == 17 || b == 20 || d.media_type == DiskMediaType::NVMe) { // BusTypeNvme(17) / BusTypeNvmeof(20)
        return "SSD (NVMe)";
    }
    if (b == 11 || b == 3 || b == 2) { // BusTypeSata / BusTypeAta / BusTypeAtapi
        return (d.media_type == DiskMediaType::HDD) ? "HDD (SATA)" : "SSD (SATA)";
    }
    if (b == 7) { // BusTypeUsb：U盘/移动固态统一明确标识 USB，机械移动硬盘显示 HDD (USB)
        return (d.media_type == DiskMediaType::HDD) ? "HDD (USB)" : "USB (USB)";
    }
    if (b == 10) { // BusTypeSas
        return (d.media_type == DiskMediaType::HDD) ? "HDD (SAS)" : "SSD (SAS)";
    }
    if (b == 1) { // BusTypeScsi
        return (d.media_type == DiskMediaType::HDD) ? "HDD (SCSI)" : "SSD (SCSI)";
    }
    if (b == 12) return "Removable (SD)";
    if (b == 13) return "Removable (MMC)";
    switch (d.media_type) {
        case DiskMediaType::SSD: return "SSD";
        case DiskMediaType::HDD: return "HDD";
        case DiskMediaType::RemovableUSB: return "USB (USB)";
        case DiskMediaType::RemovableSD: return "Removable (SD)";
        case DiskMediaType::RemovableMMC: return "Removable (MMC)";
        case DiskMediaType::Removable: return "Removable";
        case DiskMediaType::Virtual: return "Virtual";
        default: return "Unknown";
    }
}

// 总线类型简短名称（用于详情页规格栏展示）
inline const char* disk_bus_type_name(uint8_t bus_type) noexcept {
    switch (bus_type) {
        case 1: return "SCSI";
        case 2: return "ATAPI";
        case 3: return "ATA";
        case 7: return "USB";
        case 9: return "iSCSI";
        case 10: return "SAS";
        case 11: return "SATA";
        case 12: return "SD";
        case 13: return "MMC";
        case 14:
        case 15:
        case 16: return "Virtual";
        case 17: return "NVMe";
        case 19: return "UFS";
        case 20: return "NVMe-oF";
        default: return nullptr;
    }
}

struct NetworkAdapterPerformance {
    uint64_t luid = 0;
    std::string name;         // Friendly name, e.g. "Wi-Fi" / "Ethernet"
    std::string description;  // Hardware description
    std::string connection_type;
    std::string ipv4_address;
    std::string ipv6_address;
    std::string ssid;         // Wi-Fi only
    uint32_t signal_strength = 0; // 0-100 Wi-Fi
    uint64_t link_speed_bps = 0;
    bool connected = false;
    bool is_virtual = false;

    double send_bps = 0.0;
    double recv_bps = 0.0;

    PerfHistory send_kbps_history;
    PerfHistory recv_kbps_history;
};

struct GpuEngineUsage {
    std::string name; // "3D", "Copy", "Video Decode", "Video Encode", etc.
    double utilization_percent = 0.0;
    PerfHistory history;
};

struct GpuPerformance {
    uint32_t index = 0;
    uint64_t luid = 0;
    bool is_npu = false;
    std::string name;
    std::string driver_version;
    std::string driver_date;
    std::string directx_version;
    std::string physical_location;
    std::string power_source;

    uint64_t dedicated_used_bytes = 0;
    uint64_t dedicated_total_bytes = 0;
    uint64_t shared_used_bytes = 0;
    uint64_t shared_total_bytes = 0;

    double overall_utilization = 0.0;
    double temperature_c = -1.0;
    double max_temp_c = -1.0;
    double power_watts = -1.0;
    double power_limit_watts = -1.0;
    uint32_t core_clock_mhz = 0;
    uint32_t max_core_clock_mhz = 0;
    uint32_t mem_clock_mhz = 0;
    double core_voltage_v = -1.0;

    std::vector<GpuEngineUsage> engines;
    PerfHistory overall_history;
    PerfHistory dedicated_mem_history;
    PerfHistory shared_mem_history;
};

struct BatteryPerformance {
    bool present = false;
    bool ac_online = false;
    bool is_charging = false;
    uint32_t charge_percent = 0;
    double power_watts = 0.0;
    double voltage_v = 0.0;
    uint32_t design_capacity_mwh = 0;
    uint32_t full_charged_capacity_mwh = 0;
    uint32_t remaining_capacity_mwh = 0;
    uint32_t cycle_count = 0;
    uint32_t estimated_remaining_sec = 0;
    double health_percent = 100.0;
    PerfHistory charge_history;
};

struct BluetoothDeviceInfo {
    std::string name;
    std::string address;
    std::string category;
    bool connected = false;
    bool paired = false;
    bool is_ble = false;
    int battery_percent = -1;
};

struct BluetoothPerformance {
    bool present = false;
    bool radio_on = false;
    bool connectable = false;
    bool discoverable = false;
    std::string radio_name;
    std::string radio_address;
    std::string manufacturer;
    std::string lmp_version;
    uint32_t connected_count = 0;
    uint32_t paired_count = 0;
    std::vector<BluetoothDeviceInfo> devices;
    PerfHistory connected_history;
};

struct PerformanceSnapshot {
    CpuPerformance cpu;
    MemoryPerformance memory;
    std::vector<DiskPerformance> disks;
    std::vector<NetworkAdapterPerformance> networks;
    std::vector<GpuPerformance> gpus;
    std::vector<GpuPerformance> npus;
    BatteryPerformance battery;
    BluetoothPerformance bluetooth;
};

// ==================== Network Connections (TCP/UDP) ====================

struct NetworkConnectionInfo {
    std::string protocol;          // "TCP", "TCPv6", "UDP", "UDPv6"
    std::string local_addr;
    uint16_t local_port = 0;
    std::string remote_addr;
    uint16_t remote_port = 0;
    std::string state;             // "LISTEN", "ESTABLISHED", "TIME_WAIT", etc.
    uint32_t pid = 0;
    std::string process_name;
    std::string process_image_path;
    uint32_t local_addr_v4 = 0;    // network byte order for SetTcpEntry
    uint32_t remote_addr_v4 = 0;   // network byte order for SetTcpEntry
};

// ==================== App History ====================

struct AppHistoryEntry {
    std::string app_name;
    std::string package_family_name;
    std::string publisher;
    std::string icon_path;
    uint64_t cpu_time_ms = 0;
    uint64_t network_bytes = 0;
    uint64_t metered_network_bytes = 0;
    uint64_t tile_updates_bytes = 0;
    bool is_packaged = true;
};

// ==================== Startup Apps ====================

struct StartupAppInfo {
    std::string id; // Unique key for enable/disable
    std::string name;
    std::string publisher;
    std::string command;
    std::string target_path;
    std::string registry_value_name;
    std::string location;      // Human-readable source key / task path / service name
    std::string status_detail; // Optional fine-grained status label (e.g. "自动(延迟)", "引导启动")
    StartupSource source = StartupSource::RegistryCurrentUser;
    StartupImpact impact = StartupImpact::NotMeasured;
    bool enabled = true;
    bool can_toggle = true;
    bool can_delete = true;
};

// ==================== Users ====================

struct UserSessionInfo {
    uint32_t session_id = 0;
    std::string user_name;
    std::string domain;
    std::string client_name;
    std::string sid;            // Account SID string (S-1-5-21-...), empty when unknown
    std::string session_name;   // WinStation name (Console, RDP-Tcp#0, ...)
    std::string avatar_path;    // Account picture file from AccountPicture\Users, empty when none
    UserSessionState state = UserSessionState::Unknown;

    double cpu_percent = 0.0;
    uint64_t memory_bytes = 0;
    double disk_bytes_per_sec = 0.0;
    double network_bytes_per_sec = 0.0;
    double gpu_percent = 0.0;
    std::string gpu_engine;
    std::vector<uint32_t> process_pids;
};

// ==================== Services ====================

struct ServiceInfo {
    std::string name;
    std::string display_name;
    std::string description;
    std::string group; // svchost group if applicable
    uint32_t pid = 0;
    ServiceState state = ServiceState::Unknown;
    ServiceStartupType startup_type = ServiceStartupType::Unknown;
    uint32_t service_type = 0;
};

// ==================== Wait Chain Analysis ====================

struct WaitChainNode {
    uint32_t thread_id = 0;
    uint32_t process_id = 0;
    std::string object_type;
    std::string object_name;
    std::string status;
};

struct ThreadWaitChain {
    uint32_t root_thread_id = 0;
    bool is_deadlock = false;
    std::vector<WaitChainNode> nodes;
};

// ==================== Unified Immutable Snapshot ====================

struct SystemSnapshot {
    uint64_t sequence_id = 0;
    uint64_t timestamp_ms = 0;
    SampleTimes sample_times_ms;
    double sample_interval_sec = 0.0;
    bool is_elevated = false;
    bool srum_loaded = false;
    std::string srum_status;
    uint32_t last_bios_time_ms = 0;
    std::string app_history_since_date;

    std::vector<ProcessInfo> processes;
    std::vector<ProcessGroup> process_groups;
    PerformanceSnapshot performance;
    std::vector<AppHistoryEntry> app_history;
    std::vector<StartupAppInfo> startup_apps;
    std::vector<UserSessionInfo> users;
    std::vector<ServiceInfo> services;
    std::vector<NetworkConnectionInfo> connections;
};

} // namespace ktm
