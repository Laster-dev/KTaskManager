#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ktm::win32_tray {

inline constexpr UINT kAppIconResourceId = 101;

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

struct TrayCallbacks {
    void* user_data = nullptr;
    void (*on_show_activate)(void* user_data) = nullptr;
    void (*on_toggle_topmost)(void* user_data) = nullptr;
    bool (*is_topmost)(void* user_data) = nullptr;
    int (*get_update_speed)(void* user_data) = nullptr;
    void (*on_set_update_speed)(void* user_data, int speed_idx) = nullptr;
    void (*on_exit)(void* user_data) = nullptr;
};

// Direct Win32 Shell_NotifyIconW tray controller with dynamic Task-Manager-style
// live CPU usage bar icon and native context menu (zero UI-framework dependency).
class SystemTrayIcon {
public:
    SystemTrayIcon() = default;
    ~SystemTrayIcon();

    SystemTrayIcon(const SystemTrayIcon&) = delete;
    SystemTrayIcon& operator=(const SystemTrayIcon&) = delete;

    bool init(HWND target_hwnd, HINSTANCE hinst, UINT icon_res_id, TrayCallbacks callbacks);
    void update_metrics(double cpu_percent, double mem_percent);
    void shutdown();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool add_or_restore_tray_icon();
    void show_context_menu();
    void rebuild_cpu_icon(double cpu_percent);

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
    int last_cpu_bucket_ = -1;
    int last_mem_bucket_ = -1;
    wchar_t tooltip_[128]{};
};

} // namespace ktm::win32_tray
