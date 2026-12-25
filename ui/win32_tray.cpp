#include "win32_tray.hpp"

#include "ktm/i18n.hpp"
#include "ktm/win_utils.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace ktm::win32_tray {

namespace {

std::wstring trw(const char* key) {
    return ktm::win::utf8_to_wide(ktm::i18n::tr(key));
}

constexpr UINT kTrayUid = 1;
constexpr UINT kTrayCallbackMsg = WM_APP + 101;
constexpr wchar_t kTrayWndClass[] = L"KTaskManagerWin32TrayHost";
constexpr wchar_t kTrayWndTitle[] = L"KTaskManagerTray";
constexpr wchar_t kSingleInstanceMutexName[] = L"Local\\KTaskManager_SingleInstance_Mutex";
constexpr wchar_t kActivateInstanceMsgName[] = L"KTaskManager_ActivateExistingInstance";

HANDLE g_single_instance_mutex = nullptr;

constexpr UINT kCmdShow = 40001;
constexpr UINT kCmdToggleHide = 40002;
constexpr UINT kCmdTopmost = 40003;
constexpr UINT kCmdExit = 40004;
constexpr UINT kCmdSpeedHigh = 40010;
constexpr UINT kCmdSpeedNormal = 40011;
constexpr UINT kCmdSpeedLow = 40012;
constexpr UINT kCmdSpeedPaused = 40013;
constexpr UINT kCmdTrayMetricBase = 40020; // 40020..40025 (Cpu..StaticIcon)

void blend_pixel_bgra(unsigned char* px, uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    // Premultiplied BGRA (Windows 32bpp DIB / CreateIconIndirect)
    const uint32_t premul_r = (static_cast<uint32_t>(r) * a + 127) / 255;
    const uint32_t premul_g = (static_cast<uint32_t>(g) * a + 127) / 255;
    const uint32_t premul_b = (static_cast<uint32_t>(b) * a + 127) / 255;
    px[0] = static_cast<uint8_t>(premul_b);
    px[1] = static_cast<uint8_t>(premul_g);
    px[2] = static_cast<uint8_t>(premul_r);
    px[3] = a;
}

HICON create_metric_meter_hicon(double percent, TrayMetricMode mode) noexcept {
    const int w = std::clamp(::GetSystemMetrics(SM_CXSMICON), 16, 48);
    const int h = std::clamp(::GetSystemMetrics(SM_CYSMICON), 16, 48);

    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = w;
    bi.bV5Height = -h; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screen_dc = ::GetDC(nullptr);
    HBITMAP color_bmp = ::CreateDIBSection(screen_dc, reinterpret_cast<BITMAPINFO*>(&bi),
                                           DIB_RGB_COLORS, &bits, nullptr, 0);
    ::ReleaseDC(nullptr, screen_dc);
    if (!color_bmp || !bits) {
        if (color_bmp) ::DeleteObject(color_bmp);
        return nullptr;
    }

    auto* buf = static_cast<unsigned char*>(bits);
    std::memset(buf, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

    const double clamped = std::clamp(percent, 0.0, 100.0);
    const int inner_top = 2;
    const int inner_bot = h - 3;
    const int inner_h = std::max(1, inner_bot - inner_top + 1);
    int fill_rows = static_cast<int>(std::lround((clamped / 100.0) * inner_h));
    if (clamped > 0.5 && fill_rows == 0) fill_rows = 1;
    const int fill_start_y = inner_bot - fill_rows + 1;

    // 各指标专属配色（高负载统一告警红，中高负载琥珀黄）
    uint8_t bar_r = 34, bar_g = 211, bar_b = 107; // CPU: 翠绿 #22D36B
    uint8_t border_r = 110, border_g = 148, border_b = 185;
    switch (mode) {
        case TrayMetricMode::Cpu:
            bar_r = 34; bar_g = 211; bar_b = 107;
            break;
        case TrayMetricMode::Memory:
            bar_r = 167; bar_g = 139; bar_b = 250; // 亮紫 #A78BFA
            border_r = 148; border_g = 128; border_b = 205;
            break;
        case TrayMetricMode::Disk:
            bar_r = 56; bar_g = 189; bar_b = 248;  // 天蓝 #38BDF8
            border_r = 96; border_g = 165; border_b = 210;
            break;
        case TrayMetricMode::Network:
            bar_r = 45; bar_g = 212; bar_b = 191;  // 活力青 #2DD4BF
            border_r = 90; border_g = 175; border_b = 170;
            break;
        case TrayMetricMode::Gpu:
            bar_r = 251; bar_g = 146; bar_b = 60;  // 亮橙 #FB923C
            border_r = 195; border_g = 140; border_b = 98;
            break;
        case TrayMetricMode::StaticIcon:
            break;
    }
    if (clamped >= 90.0) {
        bar_r = 248; bar_g = 113; bar_b = 113; // Red
    } else if (clamped >= 75.0 && mode != TrayMetricMode::Gpu) {
        bar_r = 251; bar_g = 191; bar_b = 36;  // Amber
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned char* px = buf + (static_cast<size_t>(y) * w + x) * 4;
            const bool outer_corner =
                (x == 0 || x == w - 1) && (y == 0 || y == h - 1);
            if (outer_corner) {
                continue;
            }
            const bool border = (x == 0 || x == w - 1 || y == 0 || y == h - 1);
            if (border) {
                blend_pixel_bgra(px, border_r, border_g, border_b, 225);
                continue;
            }
            // Inner frame dark backdrop
            blend_pixel_bgra(px, 16, 26, 40, 235);
            if (x >= 2 && x <= w - 3 && y >= fill_start_y && y <= inner_bot) {
                const bool top_cap = (y == fill_start_y);
                const uint8_t cr = top_cap ? static_cast<uint8_t>(std::min(255, bar_r + 45)) : bar_r;
                const uint8_t cg = top_cap ? static_cast<uint8_t>(std::min(255, bar_g + 35)) : bar_g;
                const uint8_t cb = top_cap ? static_cast<uint8_t>(std::min(255, bar_b + 45)) : bar_b;
                blend_pixel_bgra(px, cr, cg, cb, 255);
            }
        }
    }

    HBITMAP mask_bmp = ::CreateBitmap(w, h, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = ::CreateIconIndirect(&ii);

    if (mask_bmp) ::DeleteObject(mask_bmp);
    ::DeleteObject(color_bmp);
    return icon;
}

} // namespace

void apply_window_icon(HWND hwnd, HINSTANCE hinst, UINT icon_res_id) noexcept {
    if (!hwnd || !::IsWindow(hwnd)) return;
    if (!hinst) hinst = ::GetModuleHandleW(nullptr);

    const int big_cx = ::GetSystemMetrics(SM_CXICON);
    const int big_cy = ::GetSystemMetrics(SM_CYICON);
    const int sm_cx = ::GetSystemMetrics(SM_CXSMICON);
    const int sm_cy = ::GetSystemMetrics(SM_CYSMICON);

    HICON big_icon = reinterpret_cast<HICON>(::LoadImageW(
        hinst, MAKEINTRESOURCEW(icon_res_id), IMAGE_ICON, big_cx, big_cy, LR_DEFAULTCOLOR | LR_SHARED));
    HICON sm_icon = reinterpret_cast<HICON>(::LoadImageW(
        hinst, MAKEINTRESOURCEW(icon_res_id), IMAGE_ICON, sm_cx, sm_cy, LR_DEFAULTCOLOR | LR_SHARED));

    if (big_icon) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_icon));
    }
    if (sm_icon) {
        ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sm_icon));
    }
}

void activate_window_foreground(HWND hwnd) noexcept {
    if (!hwnd || !::IsWindow(hwnd)) return;

    if (::IsIconic(hwnd)) {
        ::ShowWindow(hwnd, SW_RESTORE);
    } else if (!::IsWindowVisible(hwnd)) {
        ::ShowWindow(hwnd, SW_SHOWNORMAL);
    }

    const HWND fg = ::GetForegroundWindow();
    const DWORD fg_tid = fg ? ::GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD cur_tid = ::GetCurrentThreadId();
    bool attached = false;
    if (fg_tid != 0 && fg_tid != cur_tid) {
        attached = (::AttachThreadInput(fg_tid, cur_tid, TRUE) != FALSE);
    }

    ::BringWindowToTop(hwnd);
    ::SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    ::SetForegroundWindow(hwnd);
    ::SetActiveWindow(hwnd);
    ::SetFocus(hwnd);

    if (attached) {
        ::AttachThreadInput(fg_tid, cur_tid, FALSE);
    }
}

bool acquire_single_instance_mutex() noexcept {
    if (g_single_instance_mutex) {
        return true;
    }
    HANDLE h = ::CreateMutexW(nullptr, FALSE, kSingleInstanceMutexName);
    const DWORD err = ::GetLastError();
    if (!h) {
        // ERROR_ACCESS_DENIED means an elevated instance already created this session mutex
        return err != ERROR_ACCESS_DENIED;
    }
    if (err == ERROR_ALREADY_EXISTS) {
        ::CloseHandle(h);
        return false;
    }
    g_single_instance_mutex = h;
    return true;
}

void release_single_instance_mutex() noexcept {
    if (g_single_instance_mutex) {
        ::CloseHandle(g_single_instance_mutex);
        g_single_instance_mutex = nullptr;
    }
}

bool notify_existing_instance() noexcept {
    const UINT activate_msg = ::RegisterWindowMessageW(kActivateInstanceMsgName);
    if (activate_msg == 0) return false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        HWND existing = ::FindWindowW(kTrayWndClass, kTrayWndTitle);
        if (existing && ::IsWindow(existing)) {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(existing, &pid);
            if (pid != 0) {
                ::AllowSetForegroundWindow(pid);
            }
            ::PostMessageW(existing, activate_msg, 0, 0);
            return true;
        }
        ::Sleep(80);
    }
    return false;
}

inline constexpr ULONG_PTR kCopyDataCheckLock = 0x4B544D4Cu;

bool notify_existing_instance_check_lock(const wchar_t* path) noexcept {
    if (!path || path[0] == L'\0') return notify_existing_instance();
    const size_t len = ::wcslen(path);
    COPYDATASTRUCT cds{};
    cds.dwData = kCopyDataCheckLock;
    cds.cbData = static_cast<DWORD>((len + 1) * sizeof(wchar_t));
    cds.lpData = const_cast<wchar_t*>(path);
    for (int attempt = 0; attempt < 3; ++attempt) {
        HWND existing = ::FindWindowW(kTrayWndClass, kTrayWndTitle);
        if (existing && ::IsWindow(existing)) {
            DWORD pid = 0;
            ::GetWindowThreadProcessId(existing, &pid);
            if (pid != 0) {
                ::AllowSetForegroundWindow(pid);
            }
            DWORD_PTR res = 0;
            if (::SendMessageTimeoutW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                      SMTO_ABORTIFHUNG, 3000, &res) != 0) {
                return true;
            }
        }
        ::Sleep(80);
    }
    return false;
}

SystemTrayIcon::~SystemTrayIcon() {
    shutdown();
}

bool SystemTrayIcon::init(HWND target_hwnd, HINSTANCE hinst, UINT icon_res_id, TrayCallbacks callbacks) {
    shutdown();
    if (!target_hwnd || !::IsWindow(target_hwnd)) {
        return false;
    }

    target_hwnd_ = target_hwnd;
    hinst_ = hinst ? hinst : ::GetModuleHandleW(nullptr);
    app_icon_res_id_ = icon_res_id;
    callbacks_ = callbacks;
    taskbar_created_msg_ = ::RegisterWindowMessageW(L"TaskbarCreated");
    activate_instance_msg_ = ::RegisterWindowMessageW(kActivateInstanceMsgName);
    ::wcscpy_s(tooltip_, trw("Task Manager").c_str());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &SystemTrayIcon::wnd_proc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kTrayWndClass;
    ::RegisterClassExW(&wc);

    // Top-level zero-size hidden window (NOT HWND_MESSAGE) so we receive
    // Explorer's TaskbarCreated broadcast and single-instance activation messages.
    tray_hwnd_ = ::CreateWindowExW(
        0, kTrayWndClass, kTrayWndTitle, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, hinst_, this);
    if (!tray_hwnd_) {
        return false;
    }
    if (activate_instance_msg_ != 0) {
        // Allow lower-integrity second instances (e.g. Ctrl+Shift+Esc / Explorer context menu) to wake an elevated instance across UIPI
        ::ChangeWindowMessageFilterEx(tray_hwnd_, activate_instance_msg_, MSGFLT_ALLOW, nullptr);
    }
    ::ChangeWindowMessageFilterEx(tray_hwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    const int sm_cx = ::GetSystemMetrics(SM_CXSMICON);
    const int sm_cy = ::GetSystemMetrics(SM_CYSMICON);
    static_icon_ = reinterpret_cast<HICON>(::LoadImageW(
        hinst_, MAKEINTRESOURCEW(app_icon_res_id_), IMAGE_ICON, sm_cx, sm_cy, LR_DEFAULTCOLOR));
    rebuild_metric_icon(0.0, metric_mode_);

    return add_or_restore_tray_icon();
}

void SystemTrayIcon::set_metric_mode(TrayMetricMode mode) {
    if (metric_mode_ == mode && last_primary_bucket_ != -1) return;
    metric_mode_ = mode;
    last_primary_bucket_ = -1;
    last_tip_hash_ = -1;
    update_metrics(last_metrics_);
}

bool SystemTrayIcon::add_or_restore_tray_icon() {
    if (!tray_hwnd_) return false;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = tray_hwnd_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMsg;
    nid.hIcon = (metric_mode_ == TrayMetricMode::StaticIcon || !dynamic_icon_) ? static_icon_ : dynamic_icon_;
    ::wcsncpy_s(nid.szTip, tooltip_, _TRUNCATE);

    added_ = (::Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    return added_;
}

void SystemTrayIcon::rebuild_metric_icon(double percent, TrayMetricMode mode) {
    if (mode == TrayMetricMode::StaticIcon) return;
    HICON next = create_metric_meter_hicon(percent, mode);
    if (!next) return;
    if (dynamic_icon_) {
        ::DestroyIcon(dynamic_icon_);
    }
    dynamic_icon_ = next;
}

void SystemTrayIcon::update_metrics(const TrayMetricsSnapshot& metrics) {
    last_metrics_ = metrics;
    if (!tray_hwnd_ || !added_) return;

    const int cpu_b  = std::clamp(static_cast<int>(std::lround(metrics.cpu_percent)), 0, 100);
    const int mem_b  = std::clamp(static_cast<int>(std::lround(metrics.mem_percent)), 0, 100);
    const int disk_b = std::clamp(static_cast<int>(std::lround(metrics.disk_percent)), 0, 100);
    const int net_b  = std::clamp(static_cast<int>(std::lround(metrics.net_percent)), 0, 100);
    const int gpu_b  = std::clamp(static_cast<int>(std::lround(metrics.gpu_percent)), 0, 100);

    double primary_val = metrics.cpu_percent;
    int primary_bucket = cpu_b;
    switch (metric_mode_) {
        case TrayMetricMode::Cpu:        primary_val = metrics.cpu_percent;  primary_bucket = cpu_b; break;
        case TrayMetricMode::Memory:     primary_val = metrics.mem_percent;  primary_bucket = mem_b; break;
        case TrayMetricMode::Disk:       primary_val = metrics.disk_percent; primary_bucket = disk_b; break;
        case TrayMetricMode::Network:    primary_val = metrics.net_percent;  primary_bucket = net_b; break;
        case TrayMetricMode::Gpu:        primary_val = metrics.gpu_percent;  primary_bucket = gpu_b; break;
        case TrayMetricMode::StaticIcon: primary_val = 0.0;                  primary_bucket = 999; break;
    }

    const int net_kbps = static_cast<int>(std::lround(metrics.net_bytes_per_sec / 1024.0));
    const int tip_hash = (cpu_b * 131) ^ (mem_b * 17) ^ (disk_b * 31) ^ (gpu_b * 53) ^ (net_kbps * 7) ^ (static_cast<int>(metric_mode_) * 997);
    if (primary_bucket == last_primary_bucket_ && tip_hash == last_tip_hash_) {
        return;
    }

    const bool icon_changed = (primary_bucket != last_primary_bucket_);
    last_primary_bucket_ = primary_bucket;
    last_tip_hash_ = tip_hash;

    if (icon_changed && metric_mode_ != TrayMetricMode::StaticIcon) {
        rebuild_metric_icon(primary_val, metric_mode_);
    }

    wchar_t net_str[32]{};
    const double mbps = metrics.net_bytes_per_sec / (1024.0 * 1024.0);
    if (mbps >= 0.1) {
        std::swprintf(net_str, 32, L"%.1f MB/s", mbps);
    } else if (metrics.net_bytes_per_sec >= 1024.0) {
        std::swprintf(net_str, 32, L"%.0f KB/s", metrics.net_bytes_per_sec / 1024.0);
    } else {
        std::swprintf(net_str, 32, L"0 KB/s");
    }

    std::swprintf(tooltip_, sizeof(tooltip_) / sizeof(tooltip_[0]),
                  L"%ls\nCPU: %d%%  |  %ls: %d%%\n%ls: %d%%  |  GPU: %d%%\n%ls: %ls",
                  trw("Task Manager").c_str(),
                  cpu_b,
                  trw("Memory").c_str(), mem_b,
                  trw("Disk").c_str(), disk_b,
                  gpu_b,
                  trw("Network").c_str(), net_str);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = tray_hwnd_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_ICON | NIF_TIP;
    nid.hIcon = (metric_mode_ == TrayMetricMode::StaticIcon || !dynamic_icon_) ? static_icon_ : dynamic_icon_;
    ::wcsncpy_s(nid.szTip, tooltip_, _TRUNCATE);
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void SystemTrayIcon::show_context_menu() {
    if (!tray_hwnd_) return;

    POINT pt{};
    ::GetCursorPos(&pt);
    ::SetForegroundWindow(tray_hwnd_);
    if (callbacks_.on_show_context_menu &&
        callbacks_.on_show_context_menu(callbacks_.user_data, static_cast<int>(pt.x), static_cast<int>(pt.y))) {
        ::PostMessageW(tray_hwnd_, WM_NULL, 0, 0);
        return;
    }

    HMENU menu = ::CreatePopupMenu();
    if (!menu) return;

    const bool visible = target_hwnd_ && ::IsWindowVisible(target_hwnd_) && !::IsIconic(target_hwnd_);
    const bool topmost = callbacks_.is_topmost ? callbacks_.is_topmost(callbacks_.user_data) : false;

    if (visible) {
        ::AppendMenuW(menu, MF_STRING, kCmdToggleHide, trw("Hide to tray").c_str());
    } else {
        ::AppendMenuW(menu, MF_STRING, kCmdShow, trw("Open Task Manager").c_str());
        ::SetMenuDefaultItem(menu, kCmdShow, FALSE);
    }
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    HMENU speed_menu = ::CreatePopupMenu();
    if (speed_menu) {
        const int cur_speed = callbacks_.get_update_speed ? callbacks_.get_update_speed(callbacks_.user_data) : 1;
        ::AppendMenuW(speed_menu, MF_STRING | (cur_speed == 0 ? MF_CHECKED : MF_UNCHECKED), kCmdSpeedHigh, trw("High (0.5 s)").c_str());
        ::AppendMenuW(speed_menu, MF_STRING | (cur_speed == 1 ? MF_CHECKED : MF_UNCHECKED), kCmdSpeedNormal, trw("Normal (1 s)").c_str());
        ::AppendMenuW(speed_menu, MF_STRING | (cur_speed == 2 ? MF_CHECKED : MF_UNCHECKED), kCmdSpeedLow, trw("Low (2 s)").c_str());
        ::AppendMenuW(speed_menu, MF_STRING | (cur_speed == 3 ? MF_CHECKED : MF_UNCHECKED), kCmdSpeedPaused, trw("Paused").c_str());
        ::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(speed_menu), trw("Update speed").c_str());
    }
    HMENU metric_menu = ::CreatePopupMenu();
    if (metric_menu) {
        const int cur_mode = callbacks_.get_tray_metric_mode
            ? callbacks_.get_tray_metric_mode(callbacks_.user_data)
            : static_cast<int>(metric_mode_);
        static const char* kModeKeys[6] = {
            "CPU total usage",
            "Memory usage",
            "Disk active time",
            "Network throughput",
            "GPU total usage",
            "Static app icon"
        };
        for (int i = 0; i < 6; ++i) {
            ::AppendMenuW(metric_menu, MF_STRING | (cur_mode == i ? MF_CHECKED : MF_UNCHECKED),
                          kCmdTrayMetricBase + static_cast<UINT>(i), trw(kModeKeys[i]).c_str());
        }
        ::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(metric_menu), trw("Tray icon display").c_str());
    }
    ::AppendMenuW(menu, MF_STRING | (topmost ? MF_CHECKED : MF_UNCHECKED), kCmdTopmost, trw("Always on top").c_str());
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kCmdExit, trw("Exit Task Manager").c_str());

    ::TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, tray_hwnd_, nullptr);
    ::PostMessageW(tray_hwnd_, WM_NULL, 0, 0);
    ::DestroyMenu(menu);
}

LRESULT CALLBACK SystemTrayIcon::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SystemTrayIcon* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<SystemTrayIcon*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SystemTrayIcon*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handle_message(hwnd, msg, wp, lp);
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT SystemTrayIcon::handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
        add_or_restore_tray_icon();
        return 0;
    }

    if (msg == kTrayCallbackMsg) {
        const UINT ev = LOWORD(lp);
        if (ev == WM_LBUTTONUP) {
            if (callbacks_.on_show_activate) {
                callbacks_.on_show_activate(callbacks_.user_data);
            } else {
                activate_window_foreground(target_hwnd_);
            }
        } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            show_context_menu();
        } else if (ev == NIN_BALLOONUSERCLICK) {
            if (callbacks_.on_balloon_click) {
                callbacks_.on_balloon_click(callbacks_.user_data);
            } else if (callbacks_.on_show_activate) {
                callbacks_.on_show_activate(callbacks_.user_data);
            } else {
                activate_window_foreground(target_hwnd_);
            }
        }
        return 0;
    }

    if (msg == WM_COPYDATA) {
        const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (cds && cds->dwData == kCopyDataCheckLock && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
            const size_t wlen = cds->cbData / sizeof(wchar_t);
            std::wstring wpath(reinterpret_cast<const wchar_t*>(cds->lpData), wlen);
            while (!wpath.empty() && wpath.back() == L'\0') wpath.pop_back();
            if (!wpath.empty() && callbacks_.on_check_file_lock) {
                const int need = ::WideCharToMultiByte(CP_UTF8, 0, wpath.c_str(), static_cast<int>(wpath.size()),
                                                       nullptr, 0, nullptr, nullptr);
                if (need > 0) {
                    std::string utf8(static_cast<size_t>(need), '\0');
                    ::WideCharToMultiByte(CP_UTF8, 0, wpath.c_str(), static_cast<int>(wpath.size()),
                                          utf8.data(), need, nullptr, nullptr);
                    callbacks_.on_check_file_lock(callbacks_.user_data, utf8.c_str());
                }
            }
            return 1;
        }
        return 0;
    }

    if (activate_instance_msg_ != 0 && msg == activate_instance_msg_) {
        if (callbacks_.on_show_activate) {
            callbacks_.on_show_activate(callbacks_.user_data);
        } else {
            activate_window_foreground(target_hwnd_);
        }
        return 0;
    }

    if (msg == WM_KILLFOCUS) {
        if (callbacks_.on_context_menu_dismiss) {
            callbacks_.on_context_menu_dismiss(callbacks_.user_data);
        }
        return 0;
    }

    if (msg == WM_COMMAND) {
        const UINT cmd = LOWORD(wp);
        switch (cmd) {
            case kCmdShow:
                if (callbacks_.on_show_activate) {
                    callbacks_.on_show_activate(callbacks_.user_data);
                } else {
                    activate_window_foreground(target_hwnd_);
                }
                return 0;
            case kCmdToggleHide:
                if (target_hwnd_ && ::IsWindow(target_hwnd_)) {
                    const bool vis = ::IsWindowVisible(target_hwnd_) && !::IsIconic(target_hwnd_);
                    if (vis) {
                        ::ShowWindow(target_hwnd_, SW_HIDE);
                    } else if (callbacks_.on_show_activate) {
                        callbacks_.on_show_activate(callbacks_.user_data);
                    } else {
                        activate_window_foreground(target_hwnd_);
                    }
                }
                return 0;
            case kCmdTopmost:
                if (callbacks_.on_toggle_topmost) {
                    callbacks_.on_toggle_topmost(callbacks_.user_data);
                }
                return 0;
            case kCmdSpeedHigh:
            case kCmdSpeedNormal:
            case kCmdSpeedLow:
            case kCmdSpeedPaused:
                if (callbacks_.on_set_update_speed) {
                    callbacks_.on_set_update_speed(callbacks_.user_data, static_cast<int>(cmd - kCmdSpeedHigh));
                }
                return 0;
            case kCmdTrayMetricBase:
            case kCmdTrayMetricBase + 1:
            case kCmdTrayMetricBase + 2:
            case kCmdTrayMetricBase + 3:
            case kCmdTrayMetricBase + 4:
            case kCmdTrayMetricBase + 5: {
                const int m = static_cast<int>(cmd - kCmdTrayMetricBase);
                set_metric_mode(static_cast<TrayMetricMode>(m));
                if (callbacks_.on_set_tray_metric_mode) {
                    callbacks_.on_set_tray_metric_mode(callbacks_.user_data, m);
                }
                return 0;
            }
            case kCmdExit:
                if (callbacks_.on_exit) {
                    callbacks_.on_exit(callbacks_.user_data);
                } else if (target_hwnd_) {
                    ::PostMessageW(target_hwnd_, WM_CLOSE, 0, 0);
                }
                return 0;
            default:
                break;
        }
    }

    return ::DefWindowProcW(hwnd, msg, wp, lp);
}

void SystemTrayIcon::show_balloon_notification(const char* title_utf8, const char* body_utf8) {
    if (!added_ || !tray_hwnd_ || !title_utf8 || !body_utf8) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = tray_hwnd_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    const std::wstring wtitle = ktm::win::utf8_to_wide(title_utf8);
    const std::wstring wbody = ktm::win::utf8_to_wide(body_utf8);
    wcsncpy_s(nid.szInfoTitle, wtitle.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, wbody.c_str(), _TRUNCATE);
    ::Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void SystemTrayIcon::shutdown() {
    if (added_ && tray_hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = tray_hwnd_;
        nid.uID = kTrayUid;
        ::Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    if (tray_hwnd_) {
        ::DestroyWindow(tray_hwnd_);
        tray_hwnd_ = nullptr;
    }
    if (dynamic_icon_) {
        ::DestroyIcon(dynamic_icon_);
        dynamic_icon_ = nullptr;
    }
    if (static_icon_) {
        ::DestroyIcon(static_icon_);
        static_icon_ = nullptr;
    }
    target_hwnd_ = nullptr;
}

} // namespace ktm::win32_tray
