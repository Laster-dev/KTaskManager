#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdint>
#endif

namespace ktm::win32_tray {

#if defined(_WIN32)
inline constexpr UINT kAppIconResourceId = 101;
#else
inline constexpr unsigned int kAppIconResourceId = 101;
#endif

#if defined(_WIN32)
// Loads the embedded multi-size .ico resource and binds ICON_BIG / ICON_SMALL
// onto the target HWND so the Windows taskbar and Alt+Tab switcher display it.
void apply_window_icon(HWND hwnd, HINSTANCE hinst, UINT icon_res_id = kAppIconResourceId) noexcept;

// Forces a top-level HWND visible, restored if iconic, and brought to the
// foreground using thread input attachment to bypass Windows focus-steal lock.
void activate_window_foreground(HWND hwnd) noexcept;

// Single-instance session mutex & cross-UIPI activation helpers
bool acquire_single_instance_mutex() noexcept;
void release_single_instance_mutex() noexcept;
bool notify_existing_instance() noexcept;
bool notify_existing_instance_check_lock(const wchar_t* path) noexcept;
#else
inline bool acquire_single_instance_mutex() noexcept { return true; }
inline void release_single_instance_mutex() noexcept {}
inline bool notify_existing_instance() noexcept { return false; }
inline bool notify_existing_instance_check_lock(const wchar_t*) noexcept { return false; }
#endif

enum class TrayMetricMode : int {
    Cpu = 0,
    Memory = 1,
    Disk = 2,
    Network = 3,
    Gpu = 4,
    StaticIcon = 5
};

struct TrayMetricsSnapshot {
    double cpu_percent = 0.0;
    double mem_percent = 0.0;
    double disk_percent = 0.0;
    double net_percent = 0.0;
    double net_bytes_per_sec = 0.0;
    double gpu_percent = 0.0;
};

struct TrayCallbacks {
    void* user_data = nullptr;
    void (*on_show_activate)(void* user_data) = nullptr;
    void (*on_toggle_topmost)(void* user_data) = nullptr;
    bool (*is_topmost)(void* user_data) = nullptr;
    int (*get_update_speed)(void* user_data) = nullptr;
    void (*on_set_update_speed)(void* user_data, int speed_idx) = nullptr;
    int (*get_tray_metric_mode)(void* user_data) = nullptr;
    void (*on_set_tray_metric_mode)(void* user_data, int mode_idx) = nullptr;
    void (*on_balloon_click)(void* user_data) = nullptr;
    void (*on_exit)(void* user_data) = nullptr;
    bool (*on_show_context_menu)(void* user_data, int screen_x, int screen_y) = nullptr;
    void (*on_context_menu_dismiss)(void* user_data) = nullptr;
    void (*on_check_file_lock)(void* user_data, const char* path_utf8) = nullptr;
};

#if defined(_WIN32)
// Direct Win32 Shell_NotifyIconW tray controller with dynamic Task-Manager-style
// live metric bar icon (CPU/Memory/Disk/Network/GPU/Static) and native context menu.
class SystemTrayIcon {
public:
    SystemTrayIcon() = default;
    ~SystemTrayIcon();

    SystemTrayIcon(const SystemTrayIcon&) = delete;
    SystemTrayIcon& operator=(const SystemTrayIcon&) = delete;

    bool init(HWND target_hwnd, HINSTANCE hinst, UINT icon_res_id, TrayCallbacks callbacks);
    void set_metric_mode(TrayMetricMode mode);
    void update_metrics(const TrayMetricsSnapshot& metrics);
    void show_balloon_notification(const char* title_utf8, const char* body_utf8);
    void shutdown();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool add_or_restore_tray_icon();
    void show_context_menu();
    void rebuild_metric_icon(double percent, TrayMetricMode mode);

    HWND target_hwnd_ = nullptr;
    HWND tray_hwnd_ = nullptr;
    HINSTANCE hinst_ = nullptr;
    UINT app_icon_res_id_ = kAppIconResourceId;
    TrayCallbacks callbacks_{};

    HICON static_icon_ = nullptr;
    HICON dynamic_icon_ = nullptr;
    UINT taskbar_created_msg_ = 0;
    UINT activate_instance_msg_ = 0;
    bool added_ = false;
    TrayMetricMode metric_mode_ = TrayMetricMode::Cpu;
    TrayMetricsSnapshot last_metrics_{};
    int last_primary_bucket_ = -1;
    int last_tip_hash_ = -1;
    wchar_t tooltip_[128]{};
};
#else
class SystemTrayIcon {
public:
    void set_metric_mode(TrayMetricMode) {}
    void update_metrics(const TrayMetricsSnapshot&) {}
    void show_balloon_notification(const char*, const char*) {}
    void shutdown() {}
};
#endif

} // namespace ktm::win32_tray
