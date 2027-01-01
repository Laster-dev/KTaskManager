#include "ktm/config.hpp"
#include "ktm/i18n.hpp"

#include "ktm/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <unordered_map>

namespace ktm {

namespace {

inline std::string trim_copy(std::string_view s) { return win::trim_ascii(s); }

std::string serialize_ints(const std::vector<int>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ',';
        out += std::to_string(v[i]);
    }
    return out;
}

std::vector<int> parse_ints(const std::string& s) {
    std::vector<int> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
        tok = trim_copy(tok);
        if (!tok.empty()) {
            out.push_back(std::atoi(tok.c_str()));
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::string serialize_floats(const std::vector<float>& v) {
    std::string out;
    char buf[32]{};
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ',';
        std::snprintf(buf, sizeof(buf), "%.1f", v[i]);
        out += buf;
    }
    return out;
}

std::vector<float> parse_floats(const std::string& s) {
    std::vector<float> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
        tok = trim_copy(tok);
        if (!tok.empty()) {
            const float v = std::strtof(tok.c_str(), nullptr);
            if (std::isfinite(v) && v >= 0.0f && v <= 4000.0f) {
                out.push_back(v);
            }
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::string serialize_strings(const std::vector<std::string>& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ',';
        out += v[i];
    }
    return out;
}

std::vector<std::string> parse_strings(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string tok = (comma == std::string::npos) ? s.substr(pos) : s.substr(pos, comma - pos);
        tok = trim_copy(tok);
        if (!tok.empty()) {
            out.push_back(std::move(tok));
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::vector<uint32_t> parse_colors(const std::string& s) {
    std::vector<uint32_t> out;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t comma = s.find(',', pos);
        std::string tok = trim_copy((comma == std::string::npos) ? std::string_view(s).substr(pos)
                                                                 : std::string_view(s).substr(pos, comma - pos));
        bool had_prefix = false;
        if (tok.rfind("#", 0) == 0) { tok = tok.substr(1); had_prefix = true; }
        else if (tok.rfind("0x", 0) == 0 || tok.rfind("0X", 0) == 0) { tok = tok.substr(2); had_prefix = true; }
        if (!tok.empty()) {
            int base = 16;
            bool only_digits = true;
            for (char c : tok) {
                if (c < '0' || c > '9') { only_digits = false; break; }
            }
            if (!had_prefix && only_digits) base = 10;
            char* endp = nullptr;
            const unsigned long v = std::strtoul(tok.c_str(), &endp, base);
            if (endp && *endp == '\0') {
                out.push_back(static_cast<uint32_t>(v & 0xFFFFFFu));
            }
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::string serialize_colors(const std::vector<uint32_t>& v) {
    std::string out;
    char buf[16]{};
    for (size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += ',';
        std::snprintf(buf, sizeof(buf), "#%06X", static_cast<unsigned>(v[i] & 0xFFFFFFu));
        out += buf;
    }
    return out;
}

bool ensure_parent_dir(const std::wstring& file_path) {
    const size_t slash = file_path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash == 0) return true;
    std::wstring dir = file_path.substr(0, slash);
    const int rc = ::SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return rc == ERROR_SUCCESS || rc == ERROR_ALREADY_EXISTS || rc == ERROR_FILE_EXISTS;
}

} // namespace

std::string AppConfig::default_path() {
    wchar_t* appdata = nullptr;
    std::wstring base;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appdata)) && appdata) {
        base = appdata;
        ::CoTaskMemFree(appdata);
    } else {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = ::GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            base.assign(buf, n);
        }
    }
    if (base.empty()) {
        wchar_t temp_dir[MAX_PATH]{};
        const DWORD n = ::GetTempPathW(MAX_PATH, temp_dir);
        if (n > 0 && n < MAX_PATH) base.assign(temp_dir, n);
    }
    if (!base.empty() && base.back() != L'\\' && base.back() != L'/') {
        base += L'\\';
    }
    base += L"KTaskManager\\settings.ini";
    return win::wide_to_utf8(base);
}

AppConfig AppConfig::load(const std::string& path) {
    AppConfig cfg;
    const std::string actual = path.empty() ? default_path() : path;
    const std::wstring wpath = win::utf8_to_wide(actual);
    if (wpath.empty()) return cfg;

    win::UniqueHandle h(::CreateFileW(wpath.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) return cfg;

    LARGE_INTEGER fsz{};
    if (!::GetFileSizeEx(h.get(), &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > 1024 * 1024) {
        return cfg;
    }

    std::string raw(static_cast<size_t>(fsz.QuadPart), '\0');
    DWORD read_bytes = 0;
    if (!::ReadFile(h.get(), raw.data(), static_cast<DWORD>(raw.size()), &read_bytes, nullptr)) {
        return cfg;
    }
    raw.resize(read_bytes);

    std::unordered_map<std::string, std::string> kv;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        std::string line = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
        line = trim_copy(line);
        if (!line.empty() && line[0] != '#' && line[0] != ';' && line[0] != '[') {
            size_t eq = line.find('=');
            if (eq != std::string::npos) {
                kv[trim_copy(line.substr(0, eq))] = trim_copy(line.substr(eq + 1));
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }

    auto get_bool = [&](const char* k, bool def) {
        auto it = kv.find(k);
        if (it == kv.end()) return def;
        return it->second == "1" || it->second == "true" || it->second == "yes";
    };
    auto get_int = [&](const char* k, int def) {
        auto it = kv.find(k);
        if (it == kv.end() || it->second.empty()) return def;
        return std::atoi(it->second.c_str());
    };
    auto get_float = [&](const char* k, float def) {
        auto it = kv.find(k);
        if (it == kv.end() || it->second.empty()) return def;
        const float v = std::strtof(it->second.c_str(), nullptr);
        return std::isfinite(v) ? v : def;
    };
    auto get_str = [&](const char* k, const std::string& def) {
        auto it = kv.find(k);
        if (it == kv.end() || it->second.empty()) return def;
        return it->second;
    };
    auto get_u64 = [&](const char* k, uint64_t def) {
        auto it = kv.find(k);
        if (it == kv.end() || it->second.empty()) return def;
        return static_cast<uint64_t>(std::strtoull(it->second.c_str(), nullptr, 10));
    };

    if (kv.find("theme_mode") != kv.end()) {
        cfg.theme_mode = std::clamp(get_int("theme_mode", 0), 0, 2);
    } else if (kv.find("is_dark") != kv.end()) {
        cfg.theme_mode = get_bool("is_dark", true) ? 2 : 1;
    } else {
        cfg.theme_mode = 0;
    }
    cfg.is_dark = get_bool("is_dark", cfg.is_dark);
    cfg.backdrop_idx = std::clamp(get_int("backdrop_idx", cfg.backdrop_idx), 0, 3);
    cfg.ui_density = std::clamp(get_int("ui_density", cfg.ui_density), 0, 2);
    cfg.menu_scale_idx = std::clamp(get_int("menu_scale_idx", cfg.menu_scale_idx), 0, 3);
    cfg.hardware_acceleration = get_bool("hardware_acceleration", cfg.hardware_acceleration);
    cfg.animation_mode = std::clamp(get_int("animation_mode", cfg.animation_mode), 0, 2);
    cfg.pointer_reveal_enabled = get_bool("pointer_reveal_enabled", cfg.pointer_reveal_enabled);
    cfg.update_speed_idx = std::clamp(get_int("update_speed_idx", cfg.update_speed_idx), 0, 3);
    cfg.byte_unit_idx = std::clamp(get_int("byte_unit_idx", cfg.byte_unit_idx), 0, 2);
    cfg.language_idx = std::clamp(get_int("language_idx", cfg.language_idx), 0, i18n::kLanguageCount - 1);
    cfg.default_page = get_str("default_page", cfg.default_page);
    cfg.nav_pane_open = get_bool("nav_pane_open", cfg.nav_pane_open);
    if (auto it = kv.find("hidden_nav_pages"); it != kv.end()) cfg.hidden_nav_pages = parse_strings(it->second);

    cfg.always_on_top = get_bool("always_on_top", cfg.always_on_top);
    cfg.minimize_to_tray = get_bool("minimize_to_tray", cfg.minimize_to_tray);
    cfg.tray_metric_mode = std::clamp(get_int("tray_metric_mode", cfg.tray_metric_mode), 0, 5);
    cfg.auto_elevate_on_startup = get_bool("auto_elevate_on_startup", cfg.auto_elevate_on_startup);

    cfg.auto_check_updates = get_bool("auto_check_updates", cfg.auto_check_updates);
    cfg.update_behavior = std::clamp(get_int("update_behavior", cfg.update_behavior), 0, 2);
    cfg.update_mirror_mode = std::clamp(get_int("update_mirror_mode", cfg.update_mirror_mode), 0, 3);
    cfg.update_mirror_custom_url = get_str("update_mirror_custom_url", cfg.update_mirror_custom_url);
    cfg.update_proxy_url = get_str("update_proxy_url", cfg.update_proxy_url);
    cfg.skipped_update_version = get_str("skipped_update_version", cfg.skipped_update_version);

    cfg.font_family = get_str("font_family", cfg.font_family);
    cfg.font_size = std::clamp(get_float("font_size", cfg.font_size), 9.0f, 28.0f);
    if (kv.find("font_size") == kv.end()) {
        // 兼容旧版预设字号（0=小, 1=标准, 2=大, 3=特大），换算为等效基础字号
        static constexpr float kLegacyFontSizes[] = {11.0f, 13.0f, 14.5f, 16.5f};
        const int legacy = get_int("font_size_idx", -1);
        if (legacy >= 0 && legacy < 4) cfg.font_size = kLegacyFontSizes[legacy];
    }
    cfg.font_weight_idx = std::clamp(get_int("font_weight_idx", cfg.font_weight_idx), 0, 2);

    cfg.proc_view_mode = std::clamp(get_int("proc_view_mode", cfg.proc_view_mode), 0, 1);
    cfg.hide_system_processes = get_bool("hide_system_processes", cfg.hide_system_processes);
    cfg.cpu_show_logical_cores = get_bool("cpu_show_logical_cores", cfg.cpu_show_logical_cores);
    cfg.cpu_show_kernel_times = get_bool("cpu_show_kernel_times", cfg.cpu_show_kernel_times);
    cfg.show_virtual_network_adapters = get_bool("show_virtual_network_adapters", cfg.show_virtual_network_adapters);
    cfg.highlight_unsigned_processes = get_bool("highlight_unsigned_processes", cfg.highlight_unsigned_processes);
    if (auto it = kv.find("affinity_rules"); it != kv.end() && !it->second.empty()) {
        size_t pos_r = 0;
        while (pos_r < it->second.size()) {
            size_t semi = it->second.find(';', pos_r);
            std::string entry = (semi == std::string::npos)
                ? it->second.substr(pos_r)
                : it->second.substr(pos_r, semi - pos_r);
            size_t colon = entry.rfind(':');
            if (colon != std::string::npos && colon > 0 && colon + 1 < entry.size()) {
                std::string name = win::to_lower_ascii(entry.substr(0, colon));
                char* endp = nullptr;
                uint64_t mask = std::strtoull(entry.c_str() + colon + 1, &endp, 16);
                if (!name.empty() && mask != 0 && endp && *endp == '\0') {
                    cfg.affinity_rules[std::move(name)] = mask;
                }
            }
            if (semi == std::string::npos) break;
            pos_r = semi + 1;
        }
    }
    cfg.gpu_view_mode = std::clamp(get_int("gpu_view_mode", cfg.gpu_view_mode), 0, 2);
    cfg.gpu_focus_engine = get_str("gpu_focus_engine", cfg.gpu_focus_engine);
    cfg.perf_time_span_sec = std::clamp(get_int("perf_time_span_sec", cfg.perf_time_span_sec), 15, 900);
    cfg.monitor_time_span_sec = std::clamp(get_int("monitor_time_span_sec", cfg.monitor_time_span_sec), 15, 1800);
    if (auto it = kv.find("perf_colors"); it != kv.end() && !it->second.empty()) {
        cfg.perf_colors = parse_colors(it->second);
        if (cfg.perf_colors.size() > 8) cfg.perf_colors.resize(8);
    }
    cfg.perf_selected = get_str("perf_selected", cfg.perf_selected);
    if (auto it = kv.find("perf_sidebar_order"); it != kv.end() && !it->second.empty()) {
        std::vector<std::string> order;
        size_t pos = 0;
        while (pos < it->second.size()) {
            size_t comma = it->second.find(',', pos);
            std::string tok = (comma == std::string::npos)
                ? it->second.substr(pos)
                : it->second.substr(pos, comma - pos);
            if (!tok.empty()) order.push_back(std::move(tok));
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        cfg.perf_sidebar_order = std::move(order);
    }
    if (auto it = kv.find("perf_sidebar_width"); it != kv.end() && !it->second.empty()) {
        const float w = static_cast<float>(std::atof(it->second.c_str()));
        cfg.perf_sidebar_width = (w >= 120.0f && w <= 600.0f) ? w : 0.0f;
    }
    cfg.startup_pivot_idx = std::clamp(get_int("startup_pivot_idx", cfg.startup_pivot_idx), 0, 6);
    cfg.settings_pivot_idx = std::clamp(get_int("settings_pivot_idx", cfg.settings_pivot_idx), 0, 4);
    cfg.app_history_reset_time_ft = get_u64("app_history_reset_time_ft", cfg.app_history_reset_time_ft);

    cfg.window_width = std::clamp(get_float("window_width", cfg.window_width), 480.0f, 3840.0f);
    cfg.window_height = std::clamp(get_float("window_height", cfg.window_height), 360.0f, 2160.0f);
    if (kv.find("window_x") != kv.end() && kv.find("window_y") != kv.end()) {
        cfg.window_x = get_int("window_x", 0);
        cfg.window_y = get_int("window_y", 0);
        cfg.has_window_pos = true;
    }
    cfg.window_maximized = get_bool("window_maximized", cfg.window_maximized);

    if (auto it = kv.find("proc_visible_cols"); it != kv.end()) cfg.proc_visible_cols = parse_ints(it->second);
    if (auto it = kv.find("proc_col_widths"); it != kv.end()) cfg.proc_col_widths = parse_floats(it->second);
    cfg.proc_sort_col = get_int("proc_sort_col", cfg.proc_sort_col);
    cfg.proc_sort_dir = std::clamp(get_int("proc_sort_dir", cfg.proc_sort_dir), 0, 2);

    if (auto it = kv.find("detail_visible_cols"); it != kv.end()) cfg.detail_visible_cols = parse_ints(it->second);
    if (auto it = kv.find("detail_col_widths"); it != kv.end()) cfg.detail_col_widths = parse_floats(it->second);
    cfg.detail_sort_col = get_int("detail_sort_col", cfg.detail_sort_col);
    cfg.detail_sort_dir = std::clamp(get_int("detail_sort_dir", cfg.detail_sort_dir), 0, 2);

    return cfg;
}

bool AppConfig::save(const AppConfig& cfg, const std::string& path) {
    const std::string actual = path.empty() ? default_path() : path;
    const std::wstring wpath = win::utf8_to_wide(actual);
    if (wpath.empty()) return false;
    if (!ensure_parent_dir(wpath)) return false;

    std::string body;
    body.reserve(1024);
    auto put = [&](const char* k, const std::string& v) {
        body += k;
        body += '=';
        body += v;
        body += "\r\n";
    };

    body += "[KTaskManager]\r\n";
    put("theme_mode", std::to_string(cfg.theme_mode));
    put("is_dark", cfg.is_dark ? "1" : "0");
    put("backdrop_idx", std::to_string(cfg.backdrop_idx));
    put("ui_density", std::to_string(cfg.ui_density));
    put("menu_scale_idx", std::to_string(cfg.menu_scale_idx));
    put("hardware_acceleration", cfg.hardware_acceleration ? "1" : "0");
    put("animation_mode", std::to_string(cfg.animation_mode));
    put("pointer_reveal_enabled", cfg.pointer_reveal_enabled ? "1" : "0");
    put("update_speed_idx", std::to_string(cfg.update_speed_idx));
    put("byte_unit_idx", std::to_string(cfg.byte_unit_idx));
    put("language_idx", std::to_string(cfg.language_idx));
    put("default_page", cfg.default_page);
    put("nav_pane_open", cfg.nav_pane_open ? "1" : "0");
    if (!cfg.hidden_nav_pages.empty()) put("hidden_nav_pages", serialize_strings(cfg.hidden_nav_pages));

    put("always_on_top", cfg.always_on_top ? "1" : "0");
    put("minimize_to_tray", cfg.minimize_to_tray ? "1" : "0");
    put("tray_metric_mode", std::to_string(cfg.tray_metric_mode));
    put("auto_elevate_on_startup", cfg.auto_elevate_on_startup ? "1" : "0");

    put("auto_check_updates", cfg.auto_check_updates ? "1" : "0");
    put("update_behavior", std::to_string(cfg.update_behavior));
    put("update_mirror_mode", std::to_string(cfg.update_mirror_mode));
    put("update_mirror_custom_url", cfg.update_mirror_custom_url);
    put("update_proxy_url", cfg.update_proxy_url);
    put("skipped_update_version", cfg.skipped_update_version);

    put("font_family", cfg.font_family);
    char fbuf[32]{};
    std::snprintf(fbuf, sizeof(fbuf), "%.1f", cfg.font_size);
    put("font_size", fbuf);
    put("font_weight_idx", std::to_string(cfg.font_weight_idx));

    put("proc_view_mode", std::to_string(cfg.proc_view_mode));
    put("hide_system_processes", cfg.hide_system_processes ? "1" : "0");
    put("cpu_show_logical_cores", cfg.cpu_show_logical_cores ? "1" : "0");
    put("cpu_show_kernel_times", cfg.cpu_show_kernel_times ? "1" : "0");
    put("show_virtual_network_adapters", cfg.show_virtual_network_adapters ? "1" : "0");
    put("highlight_unsigned_processes", cfg.highlight_unsigned_processes ? "1" : "0");
    if (!cfg.affinity_rules.empty()) {
        std::string joined;
        bool first = true;
        for (const auto& [name, mask] : cfg.affinity_rules) {
            if (name.empty() || mask == 0) continue;
            if (!first) joined += ';';
            first = false;
            char mb[32]{};
            std::snprintf(mb, sizeof(mb), "%llx", static_cast<unsigned long long>(mask));
            joined += win::to_lower_ascii(name) + ":" + mb;
        }
        if (!joined.empty()) put("affinity_rules", joined);
    }
    put("gpu_view_mode", std::to_string(cfg.gpu_view_mode));
    put("gpu_focus_engine", cfg.gpu_focus_engine);
    put("perf_time_span_sec", std::to_string(cfg.perf_time_span_sec));
    put("monitor_time_span_sec", std::to_string(cfg.monitor_time_span_sec));
    if (!cfg.perf_colors.empty()) put("perf_colors", serialize_colors(cfg.perf_colors));
    put("perf_selected", cfg.perf_selected);
    if (!cfg.perf_sidebar_order.empty()) {
        std::string joined;
        for (size_t i = 0; i < cfg.perf_sidebar_order.size(); ++i) {
            if (i > 0) joined += ',';
            joined += cfg.perf_sidebar_order[i];
        }
        put("perf_sidebar_order", joined);
    }
    if (cfg.perf_sidebar_width > 0.0f) {
        char wb[32]{};
        std::snprintf(wb, sizeof(wb), "%.1f", cfg.perf_sidebar_width);
        put("perf_sidebar_width", wb);
    }
    put("startup_pivot_idx", std::to_string(cfg.startup_pivot_idx));
    put("settings_pivot_idx", std::to_string(cfg.settings_pivot_idx));
    put("app_history_reset_time_ft", std::to_string(cfg.app_history_reset_time_ft));

    char wbuf[32]{};
    std::snprintf(wbuf, sizeof(wbuf), "%.1f", cfg.window_width);
    put("window_width", wbuf);
    std::snprintf(wbuf, sizeof(wbuf), "%.1f", cfg.window_height);
    put("window_height", wbuf);
    if (cfg.has_window_pos) {
        put("window_x", std::to_string(cfg.window_x));
        put("window_y", std::to_string(cfg.window_y));
    }
    put("window_maximized", cfg.window_maximized ? "1" : "0");

    if (!cfg.proc_visible_cols.empty()) put("proc_visible_cols", serialize_ints(cfg.proc_visible_cols));
    if (!cfg.proc_col_widths.empty()) put("proc_col_widths", serialize_floats(cfg.proc_col_widths));
    put("proc_sort_col", std::to_string(cfg.proc_sort_col));
    put("proc_sort_dir", std::to_string(cfg.proc_sort_dir));

    if (!cfg.detail_visible_cols.empty()) put("detail_visible_cols", serialize_ints(cfg.detail_visible_cols));
    if (!cfg.detail_col_widths.empty()) put("detail_col_widths", serialize_floats(cfg.detail_col_widths));
    put("detail_sort_col", std::to_string(cfg.detail_sort_col));
    put("detail_sort_dir", std::to_string(cfg.detail_sort_dir));

    win::UniqueHandle h(::CreateFileW(wpath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                      nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) return false;
    DWORD written = 0;
    return ::WriteFile(h.get(), body.data(), static_cast<DWORD>(body.size()), &written, nullptr) != FALSE &&
           written == static_cast<DWORD>(body.size());
}

} // namespace ktm
