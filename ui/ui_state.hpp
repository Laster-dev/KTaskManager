#pragma once

#include "ktm/engine.hpp"
#include "ktm/i18n.hpp"
#include "ktm/process_etw_monitor.hpp"
#include "ktm/updater.hpp"
#include "ktm/wsl_manager.hpp"

namespace ktm::win32_tray { class SystemTrayIcon; }

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "kernetile.hpp"

namespace ktm::ui {

struct CachedRowIcon {
    uint64_t cache_key = 0;
    ktm::RgbaImagePtr image;
};

using RowIconMap = std::unordered_map<std::string, CachedRowIcon>;

inline constexpr float kBaseFontSize = 13.0f;   // KerneTile 基准正文字号
inline constexpr float kMinFontSize = 9.0f;
inline constexpr float kMaxFontSize = 28.0f;
inline constexpr const char* kSystemDefaultFontLabel = "System default (Segoe UI)";

// Performance curve color slots (CPU, Memory, Disk, Network, GPU, NPU, Battery, Bluetooth)
enum PerfColorSlot : int {
    kPerfColorCpu = 0,
    kPerfColorMem = 1,
    kPerfColorDisk = 2,
    kPerfColorNet = 3,
    kPerfColorGpu = 4,
    kPerfColorNpu = 5,
    kPerfColorBattery = 6,
    kPerfColorBluetooth = 7,
    kPerfColorCount = 8
};
inline constexpr std::array<uint32_t, kPerfColorCount> kDefaultPerfColors = {
    0x117DBB, 0x8B12AE, 0x4D9A06, 0xA74F01, 0x9B4DCA, 0x008575, 0x52B748, 0x0082FC
};
uint32_t perf_metric_color(int slot) noexcept;
void set_perf_metric_colors(const std::array<uint32_t, kPerfColorCount>& colors) noexcept;

struct FontWeightOption {
    const char* label;
    uint16_t weight;
};

inline constexpr FontWeightOption kFontWeightOptions[] = {
    {"Light (300)", 300},
    {"Regular (400)", 400},
    {"Bold (700)", 700},
};
inline constexpr int kFontWeightOptionCount =
    static_cast<int>(sizeof(kFontWeightOptions) / sizeof(kFontWeightOptions[0]));



struct FrozenChartSeries {
    std::string label;
    std::vector<float> vals;
    uint32_t rgb{0x117DBB};
    float stroke_w{1.3f};
    bool fill_area{true};
    bool dashed{false};
    std::function<std::string(float)> format_value;
};

struct ChartInspectState {
    bool active = false;
    bool pinned = false;              // 点击固定；悬停预览在鼠标移出图表后自动关闭
    bool data_paused = false;         // 全局更新速度处于「已暂停」
    float sample_interval_sec = 1.0f; // Fallback for padded samples without timestamps.
    ktm::SampleTimes sample_times_ms;
    std::string chart_id;
    float norm_x = 1.0f;
    float frozen_phase = 0.0f;
    float max_val = 100.0f;
    uint32_t accent_rgb = 0x117DBB;
    int grid_cols = 10;
    int grid_rows = 10;
    int sub_index = -1; // 用于 CPU 逻辑核网格标识点击了哪一个核心
    std::vector<FrozenChartSeries> frozen_series;
};

struct MonitoredProcessState {
    uint32_t pid = 0;
    ktm::SampleTimes sample_times_ms;
    std::string page_id;       // e.g. "mon:1234"
    std::string display_name;  // 程序名称
    std::string image_path;
    CachedRowIcon icon;        // 侧边栏图标（32px 高清）
    CachedRowIcon header_icon; // 监控页顶部大图标（64px/96px 高清）
    ktui::State<int> active_tab{0}; // 0=CPU, 1=内存, 2=IO, 3=网络, 4=GPU
    ktui::State<int> main_section{0}; // 0=性能曲线, 1=文件I/O, 2=线程/模块, 3=网络/DNS, 4=注册表, 5=CPU调用栈, 6=内存/缺页, 7=运行时/应用层
    ktui::State<int> sub_mode{0};     // 分类内子切换（聚合/流水、线程/模块、.NET/脚本WMI/HTTP）
    ktui::State<std::string> filter_text{""};
    ktui::State<bool> only_anomalies{false};
    ktui::State<bool> etw_paused{false};
    ktui::State<std::string> selected_detail{""};
    std::shared_ptr<ktm::ProcessEtwMonitor> etw_monitor;
    ktm::ProcessEtwSnapshot etw_snapshot;

    // 60 点历史采样曲线
    std::vector<float> cpu_history;
    std::vector<float> mem_priv_history; // MB
    std::vector<float> mem_ws_history;   // MB
    std::vector<float> io_read_history;  // KB/s
    std::vector<float> io_write_history; // KB/s
    std::vector<float> net_recv_history; // KB/s
    std::vector<float> net_send_history; // KB/s
    std::vector<float> gpu_history;      // %

    ktm::ProcessInfo latest{};
    bool has_sample = false;
};

inline constexpr int kNavPageCount = 9;
inline constexpr int kNavToggleItemCount = 11;
inline constexpr int kNavRunNewTaskIdx = 9;
inline constexpr int kNavNativeTaskmgrIdx = 10;

struct NavVisibilitySpec {
    const char* id;
    const char* label; // 英文原文，兼作 KTMT() 的翻译键
};

// Single source of truth: indices [0, kNavPageCount) are pages; the rest are footer action items.
// Used by both ui_state.cpp (config persistence / IDs) and page_tabs.cpp / main.cpp (UI labels).
// Each `label` holds the English source string, which also serves as the lookup key for KTMT().
inline constexpr NavVisibilitySpec kNavVisibilitySpecs[kNavToggleItemCount] = {
    {"processes",        "Processes"},
    {"performance",      "Performance"},
    {"app_history",      "App history"},
    {"startup",          "Startup apps"},
    {"users",            "Users"},
    {"details",          "Details"},
    {"services",         "Services"},
    {"connections",      "Connections"},
    {"file_lock",        "File lock inspector"},
    {"__run_new_task__", "Run new task"},
    {"__native_taskmgr__", "Native Task Manager"}
};

struct UiAppState : public std::enable_shared_from_this<UiAppState> {
    ktm::TaskManagerEngine engine;
    std::string config_path; // Empty selects the user's default settings file.
    bool config_read_only = false;
    ktui::Application* app = nullptr;
    std::mutex app_dispatch_mutex;
    std::atomic<bool> app_shutting_down{false};
    ktui::Window* window = nullptr;
    ktm::win32_tray::SystemTrayIcon* tray_icon = nullptr;

    // Thread-safe UI dispatcher posting that becomes a no-op once shutdown_ui_dispatch() runs,
    // preventing detached background threads from dereferencing a destroyed stack-local Application.
    bool post_to_ui(std::function<void()> fn) {
        std::lock_guard<std::mutex> lock(app_dispatch_mutex);
        if (app_shutting_down.load(std::memory_order_acquire) || !app) {
            return false;
        }
        app->dispatcher().post_task(std::move(fn));
        return true;
    }

    void shutdown_ui_dispatch() {
        std::lock_guard<std::mutex> lock(app_dispatch_mutex);
        app_shutting_down.store(true, std::memory_order_release);
        app = nullptr;
    }

    ktm::SnapshotPtr snapshot;
    std::chrono::steady_clock::time_point last_sample_time = std::chrono::steady_clock::now();
    float last_sample_period = 1.0f; // 上一帧到这一帧的实测采样间隔（秒），图表滑入用它做时长
    ktui::State<uint64_t> rev{0};
    ktui::State<std::string> nav_selected{"processes"};
    std::string last_real_nav_id{"processes"};
    ktui::State<std::string> search_query{""};

    // Settings
    ktui::State<int> theme_mode{0};        // 0=跟随系统, 1=浅色, 2=深色
    ktui::State<bool> is_dark{true};
    ktui::State<bool> always_on_top{false};
    ktui::State<bool> minimize_to_tray{false};
    ktui::State<int> tray_metric_mode{0};  // 0=CPU, 1=内存, 2=磁盘, 3=网络, 4=GPU, 5=固定图标
    std::function<void(int)> on_tray_metric_mode_changed;
    ktui::State<bool> auto_elevate_on_startup{false};
    ktui::State<bool> replace_system_taskmgr{false};
    ktui::State<bool> file_lock_context_menu{false};

    // Auto-update & acceleration proxy settings
    ktui::State<bool> auto_check_updates{true};
    ktui::State<int> update_behavior{0};      // 0=NotifyOnly, 1=AutoDownload, 2=AutoUpdate
    ktui::State<int> update_mirror_mode{0};   // 0=Direct, 1=gh-proxy.org, 2=ghfast.top, 3=Custom
    ktui::State<std::string> update_mirror_custom_url{""};
    ktui::State<std::string> update_proxy_url{""};
    std::string skipped_update_version;

    // Runtime updater state
    // 0=Idle, 1=Checking, 2=UpToDate, 3=Available, 4=Downloading, 5=ReadyToInstall, 6=Error
    ktui::State<int> update_stage{0};
    ktui::State<std::string> update_status_text{""};
    ktui::State<float> update_progress{0.0f};
    ktui::State<bool> update_progress_indeterminate{false};
    ktui::State<std::string> update_release_notes{""};
    ktui::State<bool> update_banner_open{false};
    ktui::State<std::string> update_banner_title{""};
    ktui::State<std::string> update_banner_message{""};
    ktui::State<std::string> update_banner_action_text{""};
    ktm::UpdateReleaseInfo latest_release;
    std::string downloaded_update_path;
    std::shared_ptr<std::atomic<bool>> update_busy = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> update_cancel = std::make_shared<std::atomic<bool>>(false);
    std::function<void(const std::string&, const std::string&)> on_tray_notify;
    ktui::State<int> backdrop_idx{0};      // 0=Mica, 1=MicaAlt, 2=Acrylic, 3=None
    ktui::State<int> ui_density{1};        // 0=紧凑, 1=正常, 2=宽松
    ktui::State<int> menu_scale_idx{1};    // 右键菜单大小: 0=紧凑, 1=标准, 2=大, 3=特大
    ktui::State<bool> hardware_acceleration{true};  // 默认开启硬件加速（DirectX 11），关闭后回退 CPU/GDI
    ktui::State<int> animation_mode{0};    // 0=跟随系统, 1=开启, 2=关闭
    ktui::State<bool> pointer_reveal_enabled{true};
    ktui::State<int> settings_pivot_idx{0};
    ktui::State<int> update_speed_idx{1};  // 0=High, 1=Normal, 2=Low, 3=Paused
    std::atomic<int> update_speed_atomic{1};
    int prev_non_paused_speed_idx = 1;
    ktui::State<int> byte_unit_idx{0};     // 0=Traditional (1024 KB/MB), 1=Binary IEC (KiB/MiB), 2=Decimal SI (1000 kB/MB)
    ktui::State<int> language_idx{0};     // 0=跟随系统, 1..8 具体语言
    std::function<void()> rebuild_ui;     // 语言切换后重建整个界面（由 main 注入）
    ktui::State<int> default_page_idx{0};
    std::array<ktui::State<bool>, kNavToggleItemCount> nav_page_visible{
        ktui::State<bool>{true}, ktui::State<bool>{true}, ktui::State<bool>{true},
        ktui::State<bool>{true}, ktui::State<bool>{true}, ktui::State<bool>{true},
        ktui::State<bool>{true}, ktui::State<bool>{true}, ktui::State<bool>{true},
        ktui::State<bool>{true}, ktui::State<bool>{true}
    };
    ktui::State<uint64_t> nav_menu_rev{0};
    ktui::State<bool> wsl_nav_visible{false};
    ktui::State<uint64_t> wsl_menu_rev{0};

    // WSL 2 (AF_HYPERV) state
    ktm::WslManager wsl_manager;
    ktui::State<uint64_t> wsl_rev{0};
    ktui::State<int> wsl_distro_filter_idx{0};
    ktui::State<int> wsl_view_mode{0}; // 0=扁平列表, 1=进程树
    ktui::State<uint32_t> selected_wsl_pid{0};
    std::vector<ktm::WslDistroInfo> wsl_distros;
    ktm::WslSnapshot wsl_snapshot;
    std::vector<ktm::WslProcessInfo> wsl_sorted_items;
    std::vector<uint32_t> wsl_visible_pids;
    std::unordered_map<uint32_t, ktm::WslProcessInfo> wsl_proc_by_pid;
    std::unordered_set<uint32_t> wsl_collapsed_pids;
    int wsl_sort_col = 0;
    int wsl_sort_dir = 0;
    std::chrono::steady_clock::time_point wsl_last_probe_time{};
    std::chrono::steady_clock::time_point wsl_zero_since{};
    bool wsl_has_zero_since = false;
    std::atomic<bool> wsl_probe_inflight{false};
    ktui::State<int> font_family_idx{0};   // 0=系统默认, >0=system_fonts 索引+1
    std::string active_font_family;        // 延迟枚举系统字体前保存当前生效字体族
    ktui::State<double> font_size{13.0};
    ktui::State<int> font_weight_idx{1};
    std::vector<std::string> system_fonts;
    bool system_fonts_loaded = false;

    // Processes page state
    ktui::State<uint32_t> selected_proc_pid{0};
    uint32_t pending_select_proc_pid = 0;
    std::atomic<bool> window_picker_active{false};
    ktui::State<int> proc_view_mode{0}; // 0=应用分组, 1=进程树
    ktui::State<bool> hide_system_processes{false}; // 隐藏 Windows 系统进程视图
    std::unordered_map<std::string, uint64_t> affinity_rules; // 持久化 CPU 相关性规则 (lower_proc_name -> mask)
    std::unordered_set<std::string> collapsed_categories;
    std::unordered_set<std::string> expanded_groups;
    std::unordered_set<uint32_t> collapsed_tree_pids;
    std::vector<uint32_t> proc_row_pids;
    std::shared_ptr<RowIconMap> proc_row_icons = std::make_shared<RowIconMap>();
    std::shared_ptr<std::unordered_set<std::string>> proc_elevated_rows =
        std::make_shared<std::unordered_set<std::string>>();
    std::vector<bool> proc_visible_cols;
    uint64_t proc_cols_rev = 1;
    uint64_t proc_applied_cols_rev = 0;
    std::vector<float> proc_col_widths;
    int proc_sort_col = -1;
    int proc_sort_dir = 0;

    // Details & Services jump-to-row state + dynamic Select Columns state
    ktui::State<uint32_t> selected_detail_pid{0};
    uint32_t pending_select_detail_pid = 0;
    uint32_t pending_select_service_pid = 0;
    std::vector<uint32_t> detail_row_pids;
    std::shared_ptr<RowIconMap> detail_row_icons = std::make_shared<RowIconMap>();
    std::vector<bool> detail_visible_cols;
    uint64_t detail_cols_rev = 1;
    uint64_t detail_applied_cols_rev = 0;
    std::vector<float> detail_col_widths;
    int detail_sort_col = -1;
    int detail_sort_dir = 0;

    // App History persisted reset timestamp (Windows FILETIME UTC)
    uint64_t app_history_reset_time_ft = 0;

    // Startup, Users, AppHistory & Connections icon caches & state
    std::shared_ptr<RowIconMap> app_history_row_icons = std::make_shared<RowIconMap>();
    std::shared_ptr<RowIconMap> startup_row_icons = std::make_shared<RowIconMap>();
    std::vector<ktm::StartupAppInfo> startup_sorted_items;
    std::shared_ptr<RowIconMap> user_row_icons = std::make_shared<RowIconMap>();
    std::shared_ptr<RowIconMap> user_row_avatars = std::make_shared<RowIconMap>();
    std::shared_ptr<RowIconMap> service_row_icons = std::make_shared<RowIconMap>();
    std::unordered_set<uint32_t> collapsed_users;
    std::vector<uint32_t> user_row_pids;
    std::shared_ptr<RowIconMap> conn_row_icons = std::make_shared<RowIconMap>();
    std::vector<ktm::NetworkConnectionInfo> conn_sorted_items;
    ktui::State<int> conn_pivot_idx{0}; // 0=All, 1=Listening, 2=Outbound, 3=Loopback, 4=Proxy topology
    ktui::State<int> selected_conn_idx{-1};

    // Performance curve custom colors (8 metric slots)
    std::array<uint32_t, 8> perf_colors = kDefaultPerfColors;

    // Performance page state
    // Selected item key: "cpu", "mem", "disk:0", "net:0", "gpu:0", "battery"
    ktui::State<std::string> perf_selected{"cpu"};
    std::vector<std::string> perf_sidebar_order;
    ktui::State<uint64_t> perf_sidebar_order_rev{0};
    ktui::State<float> perf_sidebar_width{0.0f};
    ktui::State<bool> cpu_show_logical_cores{false};
    ktui::State<bool> cpu_show_kernel_times{true};
    ktui::State<bool> show_virtual_network_adapters{true};
    ktui::State<bool> highlight_unsigned_processes{true};
    ktui::State<int> gpu_view_mode{0}; // 0=网格, 1=焦点, 2=列表
    ktui::State<std::string> gpu_focus_engine{"3D"};
    std::vector<std::string> gpu_slot_engines;
    ktui::State<uint64_t> gpu_slots_rev{0};
    ktui::State<float> chart_scroll_phase{0.0f};
    ktui::State<int> chart_time_span_sec{60}; // 性能页曲线时间跨度（秒），默认 60s，最大 15min
    ktui::State<int> monitor_time_span_sec{60}; // 监控进程页曲线时间跨度（秒），默认 60s，最大 30min
    ChartInspectState chart_inspect;
    ktui::State<uint64_t> chart_inspect_rev{0};
    std::chrono::steady_clock::time_point last_chart_pointer_ts{};

    // Per-process live monitoring pages (dynamic sidebar tabs, cleared on process exit or app close)
    std::vector<std::shared_ptr<MonitoredProcessState>> monitored_procs;
    ktui::State<uint64_t> monitored_procs_rev{0};
    float saved_normal_width = 1180.0f;
    float saved_normal_height = 760.0f;
    int saved_window_x = 0;
    int saved_window_y = 0;
    bool has_saved_window_pos = false;
    bool saved_window_maximized = false;
    bool nav_pane_open = false;
    bool force_quitting = false;
    std::atomic<bool> in_tray_background{false};
    std::function<void()> restore_from_tray;
    std::function<void()> hide_to_tray;

    // Startup low-privilege InfoBar visibility
    ktui::State<bool> low_priv_infobar_open{false};

    // Startup / Services / Users selection tracking
    ktui::State<int> startup_pivot_idx{0};
    ktui::State<int> selected_startup_idx{-1};
    ktui::State<int> selected_service_idx{-1};
    ktui::State<int> selected_user_idx{-1};
    std::vector<std::string> service_row_names;
    std::vector<uint32_t> service_row_pids;
    std::vector<uint32_t> user_row_sessions;

    // File Lock Inspector page state
    ktui::State<std::string> file_lock_path{""};
    ktui::State<std::string> file_lock_status{""};
    ktui::State<uint64_t> file_lock_rev{0};
    ktui::State<uint32_t> selected_file_lock_pid{0};
    std::vector<uint32_t> file_lock_pids;
    std::shared_ptr<RowIconMap> file_lock_row_icons = std::make_shared<RowIconMap>();
};

// Formatting helpers (zero-exception, snprintf-based)
void apply_motion_settings(int animation_mode, bool pointer_reveal_enabled) noexcept;
void set_byte_unit_mode(int mode) noexcept;
std::string fmt_bytes(uint64_t bytes);
std::string fmt_rate_mb(double bytes_per_sec);
std::string fmt_net_mbps(double bps);
std::string fmt_percent(double pct, int decimals = 1);
std::string fmt_uptime(uint64_t seconds);
std::string fmt_cpu_time(uint64_t time_100ns);
const char* proc_status_label(ktm::ProcessStatus s) noexcept;
const char* power_usage_label(ktm::PowerUsageLevel p) noexcept;
std::string power_usage_trend_label(ktm::PowerUsageLevel p, ktm::PowerUsageTrend t);
const char* arch_label(ktm::ProcessArchitecture a) noexcept;
const char* integrity_label(ktm::IntegrityLevel i) noexcept;
const char* service_state_label(ktm::ServiceState s) noexcept;
const char* media_type_label(ktm::DiskMediaType t) noexcept;
std::string disk_media_label(const ktm::DiskPerformance& d);
const char* user_state_label(ktm::UserSessionState s) noexcept;
float heat_from_percent(double pct) noexcept;
CachedRowIcon resolve_row_icon(ktm::IconCache& cache, const std::string& path);
CachedRowIcon resolve_row_icon_sized(ktm::IconCache& cache, const std::string& path, int pixel_size);
// Non-blocking: returns the cached icon, or the generic app icon while the real one is extracted
// on IconCache's background worker (for large cold path sets such as App History / SRUM).
CachedRowIcon resolve_row_icon_async(ktm::IconCache& cache, const std::string& path);

// Returns optional highlight color for a PE signature status:
// Unsigned -> amber yellow, Invalid/forged -> alert red, Signed/Unknown -> std::nullopt.
inline std::optional<ktui::Color> signature_status_text_color(bool is_dark, ktm::SignatureStatus st) noexcept {
    if (st == ktm::SignatureStatus::Invalid) {
        return is_dark
            ? ktui::Color{0.99f, 0.42f, 0.42f, 1.0f}
            : ktui::Color{0.80f, 0.14f, 0.14f, 1.0f};
    }
    if (st == ktm::SignatureStatus::Unsigned) {
        return is_dark
            ? ktui::Color{0.98f, 0.80f, 0.20f, 1.0f}
            : ktui::Color{0.71f, 0.35f, 0.02f, 1.0f};
    }
    return std::nullopt;
}

// Returns Name-column text_color metadata for unsigned (yellow) or invalid/forged (red) binaries.
// No-op when the Settings toggle is disabled.
inline ktui::DataGridCellMeta unsigned_binary_name_cell_meta(UiAppState& state, const std::string& image_path) {
    ktui::DataGridCellMeta meta{};
    if (!state.highlight_unsigned_processes.get() || image_path.empty()) {
        return meta;
    }
    const auto st = state.engine.signature_cache().query_async(image_path);
    meta.text_color = signature_status_text_color(state.is_dark.get(), st);
    return meta;
}
// Account picture (avatar) for the Users page, keyed by the account picture file path.
CachedRowIcon resolve_user_avatar(ktm::IconCache& cache, const std::string& path, int pixel_size = 32);
ktui::DataGridCellMeta efficiency_status_cell_meta(bool is_efficiency_mode);
ktui::DataGridCellMeta process_status_cell_meta(
    ktm::ProcessStatus status,
    bool is_efficiency_mode,
    bool show_running_dot = false);

// Pluggable KTUI v2.3 DataGrid style that draws pre-resolved Windows EXE/App RGBA icons (zero lock/Win32 during paint)
class RealIconDataGridStyle : public ktui::FluentDataGridStyle {
public:
    explicit RealIconDataGridStyle(std::shared_ptr<RowIconMap> icons,
                                   std::shared_ptr<RowIconMap> avatars = nullptr,
                                   std::shared_ptr<std::unordered_set<std::string>> trailing_badge_rows = nullptr,
                                   CachedRowIcon trailing_badge = {})
        : icons_(std::move(icons)),
          avatars_(std::move(avatars)),
          trailing_badge_rows_(std::move(trailing_badge_rows)),
          trailing_badge_(std::move(trailing_badge)) {}

    void paint(ktui::PaintContext& ctx,
               ktui::Vec2 size,
               const ktui::DataGridStyleConfig& config,
               const ktui::DataGridPaintState& state,
               const ktui::Theme& theme,
               ktui::StyleHost& host) override;

private:
    std::shared_ptr<RowIconMap> icons_;
    std::shared_ptr<RowIconMap> avatars_; // Optional round account pictures drawn in the icon slot
    std::shared_ptr<std::unordered_set<std::string>> trailing_badge_rows_;
    CachedRowIcon trailing_badge_;        // Optional badge (e.g. UAC shield) drawn after column-0 text
};

// Shared interactive dialogs
void show_run_new_task_dialog(UiAppState& state);
void show_wait_chain_dialog(uint32_t pid, const std::string& proc_name);
void show_set_affinity_dialog(UiAppState& state, uint32_t pid, const std::string& proc_name);
void show_create_dump_flow(uint32_t pid, const std::string& proc_name);
void show_process_inspector_dialog(UiAppState& state, uint32_t pid);
void show_quick_search_overlay(UiAppState& state);
void show_file_lock_inspector_flow(UiAppState& state);
void show_select_columns_modal(
    UiAppState& state,
    const std::string& title,
    const std::string& description,
    std::vector<std::string> col_titles,
    std::vector<bool>& target_visible_cols,
    uint64_t& cols_rev,
    std::function<void()> ensure_init,
    std::function<void()> reset_defaults);
void run_file_lock_check(UiAppState& state, const std::string& path);
void notify_status(const std::string& title, const ktm::Status& st);
void relaunch_self(UiAppState& state);
void relaunch_self_as_admin(UiAppState& state);
bool copy_text_to_clipboard(const std::string& utf8_text);
void apply_update_speed(UiAppState& state, int speed_idx);
void toggle_pause_update_speed(UiAppState& state);
void load_ui_config(UiAppState& state);
void save_ui_config(UiAppState& state);
ktm::UpdateProxyConfig current_update_proxy_config(const UiAppState& state);
void start_check_for_updates(const std::shared_ptr<UiAppState>& state, bool manual);
void start_download_update(const std::shared_ptr<UiAppState>& state, bool auto_install_when_ready);
void apply_downloaded_update(UiAppState& state);
void cancel_update_operation(UiAppState& state);
void ensure_system_fonts(UiAppState& state);
int font_family_index_for(UiAppState& state, const std::string& family);
std::string font_family_for_index(const UiAppState& state, int idx);
void apply_theme_mode(UiAppState& state, int mode);
void apply_font_family(UiAppState& state, int idx);
void apply_font_size(UiAppState& state, double size);
void apply_font_weight(UiAppState& state, int idx);
void apply_ui_density(UiAppState& state, int density) noexcept;
void apply_menu_scale(UiAppState& state, int idx) noexcept;
float density_row_height(const UiAppState& state) noexcept;
void release_inactive_page_caches(UiAppState& state, const std::string& active_page_id);
void trim_process_memory(UiAppState& state, bool deep_tray_release);

// Shared Win11-style vector waveform renderer (defined in page_performance.cpp)
inline constexpr uint32_t kPerfCpuColor  = 0x117DBB;
inline constexpr uint32_t kPerfMemColor  = 0x8B12AE;
inline constexpr uint32_t kPerfDiskColor = 0x4D9A06;
inline constexpr uint32_t kPerfNetColor  = 0xA74F01;
inline constexpr uint32_t kPerfGpuColor  = 0x9B4DCA;

struct WaveformSeries {
    std::vector<float> vals;
    uint32_t rgb{kPerfCpuColor};
    float stroke_w{1.3f};
    bool fill_area{true};
    bool dashed{false};
};

void draw_win11_waveform(
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const std::vector<WaveformSeries>& series_list,
    float max_val,
    uint32_t accent_rgb,
    bool is_dark,
    int grid_cols,
    int grid_rows,
    float stream_phase = 0.0f,
    const char* blit_id = nullptr);

// 图表水平滚动增量搬移跟踪 (仅 UI 线程访问)
bool chart_scroll_phase_changed(const char* blit_id, float phase);
void chart_scroll_track_reset(const char* blit_id);
void chart_scroll_track_invalidate(const char* blit_id);
void chart_scroll_tracks_clear();

void show_select_columns_modal(
    UiAppState& state,
    const std::string& title,
    const std::string& description,
    std::vector<std::string> col_titles,
    std::vector<bool>& target_visible_cols,
    uint64_t& cols_rev,
    std::function<void()> ensure_init,
    std::function<void()> reset_defaults);

void append_column_header_menu_actions(
    std::vector<ktui::MenuFlyoutItem>& items,
    std::function<void()> on_select,
    std::function<void()> on_restore);
void append_proc_terminate_items(std::vector<ktui::MenuFlyoutItem>& items, uint32_t pid);
void append_proc_inspect_items(std::vector<ktui::MenuFlyoutItem>& items, UiAppState& state, uint32_t pid);
ktui::MenuFlyoutItem make_proc_efficiency_item(uint32_t pid, bool is_eff);
ktui::MenuFlyoutItem make_proc_priority_cores_item(
    UiAppState& state, uint32_t pid, ktm::ProcessPriority cur_prio);
ktui::MenuFlyoutItem make_proc_go_to_details_item(UiAppState& state, uint32_t pid);
ktui::MenuFlyoutItem make_proc_open_location_item(const std::string& ppath);
ktui::MenuFlyoutItem make_proc_copy_item(const ktm::ProcessInfo* proc, uint32_t pid);
ktui::MenuFlyoutItem make_proc_properties_item(const std::string& ppath);
ktui::MenuFlyoutItem make_proc_dump_item(uint32_t pid, const std::string& pname, const char* dump_label);

void clear_chart_inspect(UiAppState& state);
int chart_seconds_at(const ChartInspectState& inspect, float norm_x);
void sync_inspect_timing(const UiAppState& state, ChartInspectState& inspect);

// 性能曲线时间跨度（右键菜单选项）
struct TimeSpanOption {
    int seconds;
    const char* label;
};
inline constexpr TimeSpanOption kTimeSpanOptions[] = {
    {15, "15 seconds"},
    {30, "30 seconds"},
    {60, "1 minute"},
    {180, "3 minutes"},
    {300, "5 minutes"},
    {900, "15 minutes"},
    {1800, "30 minutes"},
};
inline constexpr int kTimeSpanOptionCount =
    static_cast<int>(sizeof(kTimeSpanOptions) / sizeof(kTimeSpanOptions[0]));

// 监控进程页历史容量：覆盖 30 分钟 @ 最快采样（High 0.5s = 3600 点）
inline constexpr size_t kMonitorHistoryCapacity = 3600;

// 按时间跨度与采样周期计算应显示的采样点数（同一张图所有序列共用）
size_t history_window_points_for_span(const UiAppState& state, int span_sec, size_t max_points);
size_t history_window_points(const UiAppState& state);
size_t monitor_history_window_points(const UiAppState& state);
// 取最新 n 个采样点并左侧补零到 n 个（数值净化与原 pad_history_60 一致）
std::vector<float> history_window(const std::vector<float>& src, size_t n);
std::string time_span_label(int seconds);
std::string format_duration_short(int seconds);
std::string format_duration_ago(int seconds);
ktui::MenuFlyoutItem make_time_span_submenu(UiAppState& state, ktui::State<int>& target, int max_seconds);
int chart_seconds_ago(const ChartInspectState& inspect, int samples_ago);
ktui::WidgetPtr make_time_axis_row(UiAppState& state, std::string chart_id,
                                   std::shared_ptr<MonitoredProcessState> monitor = {});
void begin_or_update_chart_inspect(
    UiAppState& state,
    const std::string& chart_id,
    ktui::PointF local_pos,
    ktui::Vec2 sz,
    const std::function<void(ChartInspectState&)>& populate_fn,
    int sub_index = -1,
    bool pinned = false);
void draw_chart_inspect_overlay(
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const ChartInspectState& inspect,
    bool is_dark);

// Per-process live monitoring lifecycle & page builder
void start_monitoring_process(UiAppState& state, uint32_t pid, uint64_t created);
void stop_monitoring_process(UiAppState& state, uint32_t pid);
bool is_process_monitored(const UiAppState& state, uint32_t pid) noexcept;
void update_monitored_processes(UiAppState& state, const ktm::SnapshotPtr& snap);
ktui::WidgetPtr build_process_monitor_page(UiAppState& state, uint32_t pid);

int visible_nav_page_count(const UiAppState& state) noexcept;
int first_visible_nav_page_idx(const UiAppState& state) noexcept;
void set_nav_item_visibility(UiAppState& state, int idx, bool on);

// Page builders
ktui::WidgetPtr build_processes_page(UiAppState& state);
ktui::WidgetPtr build_performance_page(UiAppState& state);
ktui::WidgetPtr build_details_page(UiAppState& state);
ktui::WidgetPtr build_app_history_page(UiAppState& state);
ktui::WidgetPtr build_startup_page(UiAppState& state);
ktui::WidgetPtr build_users_page(UiAppState& state);
ktui::WidgetPtr build_services_page(UiAppState& state);
ktui::WidgetPtr build_connections_page(UiAppState& state);
ktui::WidgetPtr build_file_lock_page(UiAppState& state);
ktui::WidgetPtr build_wsl_page(UiAppState& state, const std::string& distro_name = "");
ktui::WidgetPtr build_settings_page(UiAppState& state);

void update_wsl_state(UiAppState& state, const ktm::SnapshotPtr& snap);

} // namespace ktm::ui
