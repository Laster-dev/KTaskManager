#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ktm {

struct AppConfig {
    int theme_mode = 0;           // 0=Follow system, 1=Light, 2=Dark
    bool is_dark = true;
    int backdrop_idx = 0;         // 0=Mica, 1=MicaAlt, 2=Acrylic, 3=None
    int ui_density = 1;           // 0=Compact, 1=Normal, 2=Comfortable
    int menu_scale_idx = 1;       // 0=Compact(0.85), 1=Standard(1.0), 2=Large(1.15), 3=Extra large(1.3)
    bool hardware_acceleration = true;  // Default ON (DirectX 11 GPU); when OFF uses CPU GDI
    int animation_mode = 0;       // 0=Follow System, 1=Enabled, 2=Disabled
    bool pointer_reveal_enabled = true;
    int update_speed_idx = 1;     // 0=High(0.5s), 1=Normal(1s), 2=Low(2s), 3=Paused
    int byte_unit_idx = 0;        // 0=Traditional, 1=Binary IEC, 2=Decimal SI
    int language_idx = 0;         // 0=跟随系统, 1=English, 2=简体中文, 3=繁體中文, 4=日本語, 5=한국어, 6=Français, 7=Deutsch, 8=Español
    std::string default_page = "processes";
    bool nav_pane_open = false;   // 侧边栏默认闭合
    std::vector<std::string> hidden_nav_pages;

    bool always_on_top = false;
    bool minimize_to_tray = false;
    int tray_metric_mode = 0;     // 0=CPU, 1=Memory, 2=Disk, 3=Network, 4=GPU, 5=StaticIcon
    bool auto_elevate_on_startup = false;

    // Auto-update & acceleration proxy
    bool auto_check_updates = true;
    int update_behavior = 0;      // 0=NotifyOnly, 1=AutoDownload, 2=AutoUpdate
    int update_mirror_mode = 0;   // 0=Direct, 1=gh-proxy.org, 2=ghfast.top, 3=Custom
    std::string update_mirror_custom_url;
    std::string update_proxy_url;
    std::string skipped_update_version;

    std::string font_family;      // 空字符串表示系统默认字体 (Segoe UI)
    float font_size = 13.0f;      // 基础正文字号（逻辑像素）
    int font_weight_idx = 1;      // 0=Light, 1=Regular, 2=Bold

    int proc_view_mode = 0;       // 0=grouped, 1=flat
    bool hide_system_processes = false; // 隐藏 Windows 系统进程视图
    bool cpu_show_logical_cores = false;
    bool cpu_show_kernel_times = false;
    bool show_virtual_network_adapters = true;
    bool highlight_unsigned_processes = true;
    std::unordered_map<std::string, uint64_t> affinity_rules; // 持久化 CPU 相关性规则 (lower_proc_name -> mask)
    int gpu_view_mode = 0;
    std::string gpu_focus_engine = "3D";
    int perf_time_span_sec = 60; // 性能曲线时间跨度（秒），默认 60s
    int monitor_time_span_sec = 60; // 监控进程曲线时间跨度（秒），默认 60s
    std::vector<uint32_t> perf_colors; // 性能曲线自定义颜色（RGB，最多 8 项；空表示默认色）
    std::string perf_selected = "cpu";
    std::vector<std::string> perf_sidebar_order;
    float perf_sidebar_width = 0.0f; // 0 = 按界面密度使用默认宽度
    int startup_pivot_idx = 0;
    int settings_pivot_idx = 0;
    uint64_t app_history_reset_time_ft = 0;

    float window_width = 1180.0f;
    float window_height = 760.0f;
    int window_x = 0;
    int window_y = 0;
    bool has_window_pos = false;
    bool window_maximized = false;

    std::vector<int> proc_visible_cols;
    std::vector<float> proc_col_widths;
    int proc_sort_col = -1;
    int proc_sort_dir = 0;        // 0=None, 1=Asc, 2=Desc

    std::vector<int> detail_visible_cols;
    std::vector<float> detail_col_widths;
    int detail_sort_col = -1;
    int detail_sort_dir = 0;      // 0=None, 1=Asc, 2=Desc

    [[nodiscard]] static std::string default_path();
    [[nodiscard]] static AppConfig load(const std::string& path = {});
    static bool save(const AppConfig& cfg, const std::string& path = {});
};

} // namespace ktm
