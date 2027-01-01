#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "win32_tray.hpp"
#include "ktm/config.hpp"
#include "ktm/platform_hooks.hpp"
#include "ktm/win_utils.hpp"

#if defined(_WIN32)
#include <Windows.h>
#include <objbase.h>
#endif
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <thread>

namespace ktm::ui {

namespace {
int g_byte_unit_mode = 0; // 0=Traditional, 1=IEC, 2=SI

void mark_subtree_needs_layout(ktui::RenderNode* node) {
    if (!node) return;
    node->mark_needs_layout();
    node->mark_needs_paint();
    for (ktui::RenderNode* child = node->first_child(); child; child = child->next_sibling()) {
        mark_subtree_needs_layout(child);
    }
}

std::vector<std::string> enumerate_system_font_families() {
    return ktm::platform::enumerate_system_font_families();
}
} // namespace

void apply_motion_settings(int animation_mode, bool pointer_reveal_enabled) noexcept {
    switch (animation_mode) {
        case 1:
            ktui::MotionSettings::set_animations_enabled(true);
            break;
        case 2:
            ktui::MotionSettings::set_animations_enabled(false);
            break;
        default:
            ktui::MotionSettings::reset_to_system_animations();
            break;
    }
    ktui::Theme::set_global_pointer_reveal(pointer_reveal_enabled);
}

void set_byte_unit_mode(int mode) noexcept {
    g_byte_unit_mode = std::clamp(mode, 0, 2);
}

std::string fmt_bytes(uint64_t bytes) {
    char buf[64]{};
    const double base = (g_byte_unit_mode == 2) ? 1000.0 : 1024.0;
    const char* u_kb = (g_byte_unit_mode == 1) ? "KiB" : ((g_byte_unit_mode == 2) ? "kB" : "KB");
    const char* u_mb = (g_byte_unit_mode == 1) ? "MiB" : "MB";
    const char* u_gb = (g_byte_unit_mode == 1) ? "GiB" : "GB";

    const double kb = static_cast<double>(bytes) / base;
    const double mb = kb / base;
    const double gb = mb / base;
    if (gb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.1f %s", gb, u_gb);
    } else if (mb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.1f %s", mb, u_mb);
    } else if (kb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.0f %s", kb, u_kb);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string fmt_rate_mb(double bytes_per_sec) {
    char buf[64]{};
    const double mb = bytes_per_sec / (1024.0 * 1024.0);
    if (mb >= 0.1) {
        std::snprintf(buf, sizeof(buf), "%.1f MB/s", mb);
    } else if (bytes_per_sec >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.0f KB/s", bytes_per_sec / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "0 MB/s");
    }
    return buf;
}

std::string fmt_net_mbps(double bps) {
    char buf[64]{};
    const double mbps = bps / 1'000'000.0;
    if (mbps >= 0.1) {
        std::snprintf(buf, sizeof(buf), "%.1f Mbps", mbps);
    } else if (bps >= 1000.0) {
        std::snprintf(buf, sizeof(buf), "%.0f Kbps", bps / 1000.0);
    } else {
        std::snprintf(buf, sizeof(buf), "0 Mbps");
    }
    return buf;
}

namespace {
uint32_t g_perf_metric_colors[kPerfColorCount] = {
    0x117DBB, 0x8B12AE, 0x4D9A06, 0xA74F01, 0x9B4DCA, 0x008575, 0x52B748, 0x0082FC
};
} // namespace

uint32_t perf_metric_color(int slot) noexcept {
    if (slot < 0 || slot >= kPerfColorCount) return 0x117DBB;
    return g_perf_metric_colors[static_cast<size_t>(slot)];
}

void set_perf_metric_colors(const std::array<uint32_t, kPerfColorCount>& colors) noexcept {
    for (int i = 0; i < kPerfColorCount; ++i) {
        g_perf_metric_colors[static_cast<size_t>(i)] = colors[static_cast<size_t>(i)] & 0xFFFFFFu;
    }
}

std::string fmt_percent(double pct, int decimals) {
    char buf[32]{};
    if (decimals <= 0) {
        std::snprintf(buf, sizeof(buf), "%.0f%%", pct);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f%%", pct);
    }
    return buf;
}

std::string fmt_uptime(uint64_t seconds) {
    const uint64_t days = seconds / 86400ULL;
    const uint64_t hrs = (seconds % 86400ULL) / 3600ULL;
    const uint64_t mins = (seconds % 3600ULL) / 60ULL;
    const uint64_t secs = seconds % 60ULL;
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu:%02llu",
                  static_cast<unsigned long long>(days),
                  static_cast<unsigned long long>(hrs),
                  static_cast<unsigned long long>(mins),
                  static_cast<unsigned long long>(secs));
    return buf;
}

std::string fmt_cpu_time(uint64_t time_100ns) {
    const uint64_t total_sec = time_100ns / 10'000'000ULL;
    const uint64_t hrs = total_sec / 3600ULL;
    const uint64_t mins = (total_sec % 3600ULL) / 60ULL;
    const uint64_t secs = total_sec % 60ULL;
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu",
                  static_cast<unsigned long long>(hrs),
                  static_cast<unsigned long long>(mins),
                  static_cast<unsigned long long>(secs));
    return buf;
}

const char* proc_status_label(ktm::ProcessStatus s) noexcept {
    switch (s) {
        case ktm::ProcessStatus::Running: return KTMT("Running");
        case ktm::ProcessStatus::Suspended: return KTMT("Suspended");
        case ktm::ProcessStatus::NotResponding: return KTMT("Not responding");
    }
    return "";
}

const char* power_usage_label(ktm::PowerUsageLevel p) noexcept {
    switch (p) {
        case ktm::PowerUsageLevel::VeryLow: return KTMT("Very low");
        case ktm::PowerUsageLevel::Low: return KTMT("Low");
        case ktm::PowerUsageLevel::Moderate: return KTMT("Medium");
        case ktm::PowerUsageLevel::High: return KTMT("High");
        case ktm::PowerUsageLevel::VeryHigh: return KTMT("Very high");
    }
    return KTMT("Very low");
}

std::string power_usage_trend_label(ktm::PowerUsageLevel p, ktm::PowerUsageTrend t) {
    std::string text = power_usage_label(p);
    if (t == ktm::PowerUsageTrend::Rising) {
        text += " \xE2\x86\x91"; // ↑
    } else if (t == ktm::PowerUsageTrend::Falling) {
        text += " \xE2\x86\x93"; // ↓
    }
    return text;
}

const char* arch_label(ktm::ProcessArchitecture a) noexcept {
    switch (a) {
        case ktm::ProcessArchitecture::X64: return "x64";
        case ktm::ProcessArchitecture::X86: return "x86";
        case ktm::ProcessArchitecture::Arm64: return "ARM64";
        default: return "-";
    }
}

const char* integrity_label(ktm::IntegrityLevel i) noexcept {
    switch (i) {
        case ktm::IntegrityLevel::System: return KTMT("System");
        case ktm::IntegrityLevel::High: return KTMT("High");
        case ktm::IntegrityLevel::Medium: return KTMT("Medium");
        case ktm::IntegrityLevel::Low: return KTMT("Low");
        case ktm::IntegrityLevel::Untrusted: return KTMT("Untrusted");
        default: return "-";
    }
}

const char* service_state_label(ktm::ServiceState s) noexcept {
    switch (s) {
        case ktm::ServiceState::Running: return KTMT("Running");
        case ktm::ServiceState::Stopped: return KTMT("Stopped");
        case ktm::ServiceState::Paused: return KTMT("Paused");
        case ktm::ServiceState::StartPending: return KTMT("Starting");
        case ktm::ServiceState::StopPending: return KTMT("Stopping");
        default: return KTMT("Unknown");
    }
}

const char* media_type_label(ktm::DiskMediaType t) noexcept {
    switch (t) {
        case ktm::DiskMediaType::NVMe: return "SSD (NVMe)";
        case ktm::DiskMediaType::SSD: return "SSD";
        case ktm::DiskMediaType::HDD: return "HDD";
        case ktm::DiskMediaType::Removable: return KTMT("Removable");
        case ktm::DiskMediaType::RemovableUSB: return KTMT("Removable (USB)");
        case ktm::DiskMediaType::RemovableSD: return KTMT("Removable (SD)");
        case ktm::DiskMediaType::RemovableMMC: return KTMT("Removable (MMC)");
        case ktm::DiskMediaType::Virtual: return KTMT("Virtual");
        default: return KTMT("Unknown");
    }
}

std::string disk_media_label(const ktm::DiskPerformance& d) {
    std::string s = ktm::disk_media_bus_label(d);
    if (s == "Removable") return KTMT("Removable");
    if (s == "Removable (SD)") return KTMT("Removable (SD)");
    if (s == "Removable (MMC)") return KTMT("Removable (MMC)");
    if (s == "Virtual") return KTMT("Virtual");
    if (s == "Unknown") return KTMT("Unknown");
    return s;
}

const char* user_state_label(ktm::UserSessionState s) noexcept {
    switch (s) {
        case ktm::UserSessionState::Active: return KTMT("Active");
        case ktm::UserSessionState::Connected: return KTMT("Connected");
        case ktm::UserSessionState::Disconnected: return KTMT("Disconnected");
        case ktm::UserSessionState::Idle: return KTMT("Idle");
        default: return KTMT("Unknown");
    }
}

float heat_from_percent(double pct) noexcept {
    if (pct < 0.5) return 0.0f;
    if (pct < 10.0) {
        return static_cast<float>(0.12 + (pct / 10.0) * 0.28);
    }
    if (pct < 50.0) {
        return static_cast<float>(0.40 + ((pct - 10.0) / 40.0) * 0.45);
    }
    return static_cast<float>(std::clamp(0.85 + ((pct - 50.0) / 50.0) * 0.15, 0.85, 1.0));
}

namespace {

uint64_t hash_icon_key(const std::string& path) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : path) {
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        h ^= c;
        h *= 1099511628211ULL;
    }
    return (h == 0) ? 1ULL : (h | 0x8000000000000000ULL);
}

} // namespace

CachedRowIcon resolve_row_icon(ktm::IconCache& cache, const std::string& path) {
    CachedRowIcon out;
    out.cache_key = hash_icon_key(path.empty() ? "__default_app__" : path);
    out.image = cache.get_icon_for_path(path, false);
    return out;
}

CachedRowIcon resolve_row_icon_sized(ktm::IconCache& cache, const std::string& path, int pixel_size) {
    CachedRowIcon out;
    const int dim = std::clamp(pixel_size, 16, 256);
    out.cache_key = hash_icon_key((path.empty() ? "__default_app__" : path) + "#z" + std::to_string(dim));
    out.image = cache.get_icon_for_path_sized(path, dim);
    return out;
}

CachedRowIcon resolve_user_avatar(ktm::IconCache& cache, const std::string& path, int pixel_size) {
    CachedRowIcon out;
    const int dim = std::clamp(pixel_size, 16, 256);
    out.cache_key = hash_icon_key((path.empty() ? "__default_user__" : path) + "#" + std::to_string(dim));
    out.image = cache.get_user_picture(path, dim);
    return out;
}

CachedRowIcon resolve_row_icon_async(ktm::IconCache& cache, const std::string& path) {
    CachedRowIcon out;
    out.image = cache.try_get_icon_for_path(path, false);
    if (out.image) {
        out.cache_key = hash_icon_key(path.empty() ? "__default_app__" : path);
    } else {
        // Not extracted yet: draw the generic app icon under its own texture key so the real
        // icon (keyed by path) is uploaded fresh once the background worker finishes.
        out.cache_key = hash_icon_key("__default_app__");
        out.image = cache.default_app_icon(false);
    }
    return out;
}

ktui::DataGridCellMeta efficiency_status_cell_meta(bool is_efficiency_mode) {
    if (!is_efficiency_mode) {
        return ktui::DataGridCellMeta{};
    }
    // Windows 11 Efficiency Mode green leaf SVG icon
    return ktui::DataGridCellMeta{
        .icon_svg = "M17 8C8 10 5.9 16.17 3.82 21.34l1.89.66.95-2.3c.48.17.98.3 1.34.3C19 20 22 3 22 3c-1 2-8 2.25-13 3.25S2 11.5 2 13.5s1.75 3.75 1.75 3.75C7 8 17 8 17 8z",
        .icon_tint = ktui::Color{0.42f, 0.80f, 0.37f, 1.0f}
    };
}

ktui::DataGridCellMeta process_status_cell_meta(
    ktm::ProcessStatus status,
    bool is_efficiency_mode,
    bool show_running_dot) {
    if (status == ktm::ProcessStatus::NotResponding) {
        // Red exclamation-circle alert icon
        return ktui::DataGridCellMeta{
            .icon_svg = "M12 2C6.48 2 2 6.48 2 12s4.48 10 10 10 10-4.48 10-10S17.52 2 12 2zm1 15h-2v-2h2v2zm0-4h-2V7h2v6z",
            .icon_tint = ktui::Color{0.96f, 0.32f, 0.32f, 1.0f}
        };
    }
    if (status == ktm::ProcessStatus::Suspended) {
        // Win11 TaskMgr Suspended yellow pause-circle icon (#FCE100)
        return ktui::DataGridCellMeta{
            .icon_svg = "M12 2C6.48 2 2 6.48 2 12s4.48 10 10 10 10-4.48 10-10S17.52 2 12 2zm-1 14H9V8h2v8zm4 0h-2V8h2v8z",
            .icon_tint = ktui::Color{0.99f, 0.88f, 0.0f, 1.0f}
        };
    }
    if (is_efficiency_mode) {
        return efficiency_status_cell_meta(true);
    }
    if (show_running_dot && status == ktm::ProcessStatus::Running) {
        // Compact green running indicator dot (Details page)
        return ktui::DataGridCellMeta{
            .icon_svg = "M12 7a5 5 0 1 0 0 10 5 5 0 0 0 0-10z",
            .icon_tint = ktui::Color{0.30f, 0.78f, 0.44f, 1.0f}
        };
    }
    return ktui::DataGridCellMeta{};
}

void RealIconDataGridStyle::paint(
    ktui::PaintContext& ctx,
    ktui::Vec2 size,
    const ktui::DataGridStyleConfig& config,
    const ktui::DataGridPaintState& state,
    const ktui::Theme& theme,
    ktui::StyleHost& host) {
    ktui::FluentDataGridStyle::paint(ctx, size, config, state, theme, host);

    if (!icons_ || icons_->empty()) {
        return;
    }

    const ktui::Rect body_vp = ktui::Rect::from_xywh(
        state.body_rect.min_x,
        state.body_rect.min_y,
        std::max(0.0f, state.body_rect.width() - state.reserved_right),
        std::max(0.0f, state.body_rect.height() - state.reserved_bottom));
    if (body_vp.width() <= 4.0f || body_vp.height() <= 4.0f) {
        return;
    }

    const float row_h = (config.row_height > 0.0f) ? config.row_height : 30.0f;
    const float scroll_rs = (ctx.render_scale() > 0.01f) ? ctx.render_scale() : 1.0f;
    const float scroll_y = state.scroll ? (static_cast<float>(std::lround(state.scroll->offset() * scroll_rs)) / scroll_rs) : 0.0f;
    const float round_scroll_y = scroll_y;

    float icons_clip_top = body_vp.min_y;
    if (round_scroll_y > 0.5f && state.row_visuals && !state.order.empty()) {
        const bool has_tops = (state.row_tops && state.row_tops->size() == state.order.size() + 1);
        int sticky_vi = -1;
        int next_vi = -1;
        for (size_t vi = 0; vi < state.order.size(); ++vi) {
            const size_t o = state.order[vi];
            if (o >= state.row_visuals->size() || !(*state.row_visuals)[o].is_group_header) continue;
            const float y0 = has_tops ? (*state.row_tops)[vi] : (static_cast<float>(vi) * row_h);
            if (std::round(y0) < round_scroll_y) {
                sticky_vi = static_cast<int>(vi);
            } else {
                next_vi = static_cast<int>(vi);
                break;
            }
        }
        if (sticky_vi >= 0) {
            const size_t s_orig = state.order[static_cast<size_t>(sticky_vi)];
            const ktui::DataGridRowVisual& srv = (*state.row_visuals)[s_orig];
            if (srv.has_children && srv.expand_anim > 0.01f) {
                float sticky_y = body_vp.min_y;
                if (next_vi >= 0) {
                    const float next_y0 = has_tops ? (*state.row_tops)[static_cast<size_t>(next_vi)] : (static_cast<float>(next_vi) * row_h);
                    const float next_ry = body_vp.min_y + std::round(next_y0) - round_scroll_y;
                    if (next_ry < body_vp.min_y + row_h) {
                        sticky_y = next_ry - row_h;
                    }
                }
                icons_clip_top = std::max(body_vp.min_y, sticky_y + row_h);
            }
        }
    }

    const ktui::Rect icons_vp = ktui::Rect::from_xywh(
        body_vp.min_x,
        icons_clip_top,
        body_vp.width(),
        std::max(0.0f, body_vp.max_y - icons_clip_top));

    if (state.scroll) {
        ktui::ScrollableController::push_feathered_clip_2d(
            ctx, icons_vp, 4.0f, state.scroll->physics(), state.scroll_x, state.max_scroll_x,
            config.edge_feather, config.feather_size);
    } else {
        ctx.push_clip(icons_vp);
    }

    const size_t vis_count = state.order.size();
    for (size_t v = 0; v < vis_count; ++v) {
        const float y_top = (state.row_tops && v < state.row_tops->size()) ? (*state.row_tops)[v] : (static_cast<float>(v) * row_h);
        const float y_bot = (state.row_tops && v + 1 < state.row_tops->size()) ? (*state.row_tops)[v + 1] : (y_top + row_h);
        const float ry = body_vp.min_y + y_top - scroll_y;
        const float cur_rh = y_bot - y_top;
        if (ry + cur_rh < body_vp.min_y) continue;
        if (ry > body_vp.max_y) break;
        if (cur_rh < 12.0f) continue;

        const size_t orig = state.order[v];
        const ktui::DataGridRowVisual* rv = (state.row_visuals && orig < state.row_visuals->size())
                                                ? &(*state.row_visuals)[orig]
                                                : nullptr;
        if (!rv || rv->is_group_header || rv->row_id.empty()) continue;

        const float rscale = (ctx.render_scale() > 0.01f) ? ctx.render_scale() : 1.0f;
        const float ui_s = std::max(0.5f, ktui::Window::global_ui_scale());
        const float dpi_s = rscale / ui_s;
        const float inv_r = 1.0f / rscale;
        const float indent_px = static_cast<float>(rv->depth) * 18.0f;
        const float cell_x = body_vp.min_x - std::round(state.scroll_x);

        const CachedRowIcon* ci = nullptr;
        bool is_avatar = false;
        if (avatars_ && !avatars_->empty()) {
            auto av = avatars_->find(rv->row_id);
            if (av != avatars_->end() && av->second.image && av->second.image->valid()) {
                ci = &av->second;
                is_avatar = true;
            }
        }
        if (!ci) {
            auto it = icons_->find(rv->row_id);
            if (it != icons_->end()) {
                ci = &it->second;
            }
        }
        if (ci && ci->image && ci->image->valid()) {
            const float target_px = std::round(16.0f * dpi_s);
            const float draw_w = target_px * inv_r;
            const float draw_h = target_px * inv_r;
            const float slot_x = cell_x + 6.0f + indent_px + 20.0f;
            const float icon_x = std::round((slot_x + (16.0f - draw_w) * 0.5f) * rscale) * inv_r;
            const float icon_y = std::round((ry + (cur_rh - draw_h) * 0.5f) * rscale) * inv_r;

            ctx.draw_direct_image(
                ci->cache_key,
                ktui::Rect::from_xywh(icon_x, icon_y, draw_w, draw_h),
                ci->image->width,
                ci->image->height,
                ci->image->pixels.data(),
                is_avatar ? draw_w * 0.5f : 0.0f);
        }

        if (trailing_badge_rows_ && !trailing_badge_rows_->empty() &&
            trailing_badge_.image && trailing_badge_.image->valid() &&
            trailing_badge_rows_->count(rv->row_id) > 0 &&
            !state.col_widths.empty() && orig < state.rows.size() && !state.rows[orig].empty()) {
            const float cw = state.col_widths[0];
            const float text_left = cell_x + 6.0f + indent_px + 20.0f + (!rv->icon_svg.empty() ? 20.0f : 0.0f);
            const float avail_w = std::max(0.0f, (cell_x + cw - 32.0f) - text_left);
            const ktui::Vec2 ts = ktui::TextMeasure::measure(
                state.rows[orig][0], 13.0f, ktui::FontWeight::Regular, false, "", config.tabular_nums);
            const float drawn_text_w = std::min(ts.x, avail_w);
            const float badge_px = std::round(14.0f * dpi_s);
            const float badge_w = badge_px * inv_r;
            const float badge_h = badge_w;
            const float badge_x = std::round((text_left + drawn_text_w + 5.0f) * rscale) * inv_r;
            const float badge_y = std::round((ry + (cur_rh - badge_h) * 0.5f) * rscale) * inv_r;
            if (badge_x + badge_w <= cell_x + cw - 2.0f) {
                ctx.draw_direct_image(
                    trailing_badge_.cache_key,
                    ktui::Rect::from_xywh(badge_x, badge_y, badge_w, badge_h),
                    trailing_badge_.image->width,
                    trailing_badge_.image->height,
                    trailing_badge_.image->pixels.data(),
                    0.0f);
            }
        }

        // Non-column-0 native badge cells (e.g., Details page "Elevated" column marked with "M0 0")
        if (trailing_badge_.image && trailing_badge_.image->valid() && !rv->cell_meta.empty()) {
            float cx = cell_x;
            for (size_t c = 0; c < state.col_widths.size(); ++c) {
                const float cw = state.col_widths[c];
                if (c > 0 && c < rv->cell_meta.size() && rv->cell_meta[c].icon_svg == "M0 0") {
                    const float badge_px = std::round(14.0f * dpi_s);
                    const float badge_w = badge_px * inv_r;
                    const float badge_h = badge_w;
                    const float badge_x = std::round((cx + cw - 23.0f) * rscale) * inv_r;
                    const float badge_y = std::round((ry + (cur_rh - badge_h) * 0.5f) * rscale) * inv_r;
                    if (badge_x >= cx + 2.0f && badge_x + badge_w <= cx + cw - 2.0f) {
                        ctx.draw_direct_image(
                            trailing_badge_.cache_key,
                            ktui::Rect::from_xywh(badge_x, badge_y, badge_w, badge_h),
                            trailing_badge_.image->width,
                            trailing_badge_.image->height,
                            trailing_badge_.image->pixels.data(),
                            0.0f);
                    }
                }
                cx += cw;
            }
        }
    }

    ctx.pop_clip();
}

void notify_status(const std::string& title, const ktm::Status& st) {
    if (st.ok()) {
        return; // Keep UI clean: only surface errors via Toast
    }
    std::string msg = st.message.empty() ? KTMT("Operation failed (administrator rights may be required)") : st.message;
    ktui::Toast(msg)
        .title(title)
        .severity(ktui::ToastSeverity::Error)
        .show();
}

void relaunch_self(UiAppState& state) {
    save_ui_config(state);
    if (state.window) {
        state.window->hide();
    }
    ktm::win32_tray::release_single_instance_mutex();
    const bool ok = ktm::platform::relaunch_current_executable();
    if (ok && state.app) {
        state.force_quitting = true;
        state.app->quit(0);
    } else {
        ktm::win32_tray::acquire_single_instance_mutex();
        if (state.window) {
            state.window->show();
        }
        ktui::Toast(KTMT("Failed to restart Task Manager. Please reopen it manually."))
            .title(KTMT("Restart failed"))
            .severity(ktui::ToastSeverity::Error)
            .show();
    }
}

void relaunch_self_as_admin(UiAppState& state) {
#if !defined(_WIN32)
    (void)state;
    return;
#else
    save_ui_config(state);
    // Hide the old window immediately and run elevation off the UI thread so the old window
    // never freezes or appears "Not Responding" while COM/TaskScheduler/UAC spawns the new process.
    if (state.window) {
        state.window->hide();
    }
    ktm::win32_tray::release_single_instance_mutex();

    auto st_ptr = state.shared_from_this();
    std::thread([st_ptr]() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ktm::Status res = ktm::Status::success();
        if (!ktm::SystemController::try_launch_via_scheduled_task()) {
            res = ktm::SystemController::relaunch_as_admin();
        }
        if (SUCCEEDED(hr)) {
            ::CoUninitialize();
        }

        st_ptr->post_to_ui([st_ptr, res]() {
            if (res.ok()) {
                st_ptr->force_quitting = true;
                if (st_ptr->app) {
                    st_ptr->app->quit(0);
                }
            } else {
                ktm::win32_tray::acquire_single_instance_mutex();
                if (st_ptr->window) {
                    st_ptr->window->show();
                }
                notify_status(KTMT("Administrator elevation"), res);
            }
        });
    }).detach();
#endif
}

void show_run_new_task_dialog(UiAppState& state) {
    if (!state.window) return;
    const bool is_admin = ktm::SystemController::is_elevated();
    ktui::State<std::string> cmd_text{""};
    ktui::State<int> priv_idx{is_admin ? 2 : 1};
    auto overlay_id = std::make_shared<uint64_t>(0);
    auto launched = std::make_shared<bool>(false);

    auto trim_ws = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
            s.erase(s.begin());
        }
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
            s.pop_back();
        }
        return s;
    };

    auto launch_task = [priv_idx, launched, trim_ws](const std::string& raw_cmd) {
        if (*launched) return;
        std::string cmd = trim_ws(raw_cmd);
        if (cmd.empty()) return;
        *launched = true;
        // All five levels are selectable regardless of the current
        // token: elevated levels are routed through the registered
        // CMSTPLUA launcher (or the token relay for SYSTEM/TI).
        constexpr int max_idx = 4;
        const int idx = std::clamp(priv_idx.get(), 0, max_idx);
        auto level = static_cast<ktm::RunPrivilegeLevel>(idx);
        auto st = ktm::SystemController::run_new_task(cmd, {}, level);
        if (st.ok()) {
            ktm::SystemController::record_run_mru_history(cmd);
        }
        notify_status(KTMT("Run new task"), st);
    };

    auto run_history = ktm::SystemController::get_run_mru_history();
    std::vector<ktui::ComboBoxItem> history_items;
    history_items.reserve(run_history.size());
    for (const auto& h : run_history) {
        history_items.emplace_back(h);
    }

    ktui::WidgetPtr input_widget = ktui::ComboBox(std::move(history_items))
        .is_editable(true)
        .placeholder(KTMT("e.g. cmd, powershell, regedit, or a full program path"))
        .width(0.0f)
        .bind_two_way(cmd_text)
        .on_submit([&state, overlay_id, launch_task, trim_ws](const std::string& submitted) {
            std::string cmd = trim_ws(submitted);
            if (cmd.empty()) return;
            if (state.app) {
                state.app->dispatcher().post_task([&state, overlay_id, launch_task, cmd = std::move(cmd)]() {
                    if (*overlay_id != 0 && state.window) {
                        const uint64_t id = *overlay_id;
                        *overlay_id = 0;
                        state.window->hide_overlay(id);
                    }
                    launch_task(cmd);
                });
            } else {
                launch_task(cmd);
            }
        });

    ktui::WidgetPtr body = ktui::VStack {
        input_widget,
        ktui::HStack {
            ktui::Text(KTMT("Run privilege level:"))
                .font_size(12.5f)
                .color(ktui::ThemeContext::current().colors.text_secondary),
            ktui::Expanded {
                ktui::ComboBox({
                    ktui::ComboBoxItem(KTMT("Low integrity")),
                    ktui::ComboBoxItem(KTMT("Standard user (Medium)")),
                    ktui::ComboBoxItem(KTMT("Administrator")),
                    ktui::ComboBoxItem(KTMT("SYSTEM (NT AUTHORITY\\SYSTEM)")),
                    ktui::ComboBoxItem(KTMT("TrustedInstaller (NT SERVICE\\TrustedInstaller)"))
                })
                .bind_two_way(priv_idx)
            }
        }
        .spacing(10.0f)
        .align_items(ktui::AlignItems::Center)
    }
    .spacing(12.0f)
    .align_items(ktui::AlignItems::Stretch);

    *overlay_id = ktui::ContentDialog(KTMT("Create new task"))
        .content(KTMT("Enter the name of a program, folder, document, or Internet resource, and choose the target privilege level."))
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .close_button(KTMT("Cancel"))
        .width(480.0f)
        .on_result([cmd_text, launch_task](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Primary) {
                launch_task(cmd_text.get());
            }
        })
        .show();

    auto focus_input = [&state, weak_rn = std::weak_ptr<ktui::RenderBox>(input_widget->render_node())]() {
        if (!state.window) return;
        if (auto node = weak_rn.lock()) {
            auto cb = std::static_pointer_cast<ktui::RenderComboBox>(node);
            if (cb && cb->input_box()) {
                state.window->focus_manager().request_focus(cb->input_box().get(), false);
            } else {
                state.window->focus_manager().request_focus(node.get(), false);
            }
        } else {
            state.window->focus_manager().focus_next(nullptr, false);
        }
        state.window->request_redraw();
    };
    if (state.app) {
        state.app->dispatcher().post_task(std::move(focus_input));
    } else {
        focus_input();
    }
}

void show_wait_chain_dialog(uint32_t pid, const std::string& proc_name) {
    auto res = ktm::ProcessController::analyze_wait_chain(pid);
    std::string body;
    if (!res.ok()) {
        body = KTMT("Unable to analyze the wait chain: ") + res.status.message;
    } else if (res.value.empty()) {
        body = proc_name + KTMT(" is running normally; no blocking wait chain detected.");
    } else {
        int deadlocks = 0;
        int blocked = 0;
        for (const auto& ch : res.value) {
            if (ch.is_deadlock) ++deadlocks;
            if (ch.nodes.size() > 1) ++blocked;
        }
        char hdr[160]{};
        std::snprintf(hdr, sizeof(hdr), KTMT("Process %s (PID %u): %zu threads checked, %d with wait chains, %d deadlocks.\n"),
                      proc_name.c_str(), pid, res.value.size(), blocked, deadlocks);
        body = hdr;
        int shown = 0;
        for (const auto& ch : res.value) {
            if (ch.nodes.size() <= 1 && !ch.is_deadlock) continue;
            char line[160]{};
            std::snprintf(line, sizeof(line), KTMT("• Thread %u %s (%zu nodes)\n"),
                          ch.root_thread_id, ch.is_deadlock ? KTMT("[deadlock]") : KTMT("[waiting]"), ch.nodes.size());
            body += line;
            if (++shown >= 8) break;
        }
        if (shown == 0) {
            body += KTMT("All threads are scheduled normally; no external resource deadlocks.");
        }
    }

    ktui::ContentDialog(KTMT("Analyze wait chain"))
        .content(body)
        .close_button(KTMT("Close"))
        .width(480.0f)
        .show();
}

void show_set_affinity_dialog(UiAppState& state, uint32_t pid, const std::string& proc_name) {
    if (!state.window) return;
    auto aff = ktm::ProcessController::get_affinity(pid);
    if (!aff.ok()) {
        notify_status(KTMT("Set affinity"), aff.status);
        return;
    }

    const uint64_t sys_mask = aff.value.system_mask;
    auto mask_state = std::make_shared<ktui::State<uint64_t>>(aff.value.process_mask);
    auto syncing = std::make_shared<bool>(false);

    std::vector<uint8_t> is_p_core;
    if (state.snapshot) {
        is_p_core = state.snapshot->performance.cpu.logical_is_p_core;
    }
    const bool hybrid_cpu = !is_p_core.empty();
    uint64_t p_mask = 0;
    uint64_t e_mask = 0;
    if (hybrid_cpu) {
        for (uint32_t cpu = 0; cpu < 64 && cpu < is_p_core.size(); ++cpu) {
            if ((sys_mask & (1ULL << cpu)) == 0) continue;
            if (is_p_core[cpu] != 0) p_mask |= (1ULL << cpu);
            else e_mask |= (1ULL << cpu);
        }
    }

    std::vector<ktui::WidgetPtr> checks;
    for (uint32_t cpu = 0; cpu < 64; ++cpu) {
        if ((sys_mask & (1ULL << cpu)) == 0) continue;
        std::string label = "CPU " + std::to_string(cpu);
        if (hybrid_cpu && cpu < is_p_core.size()) {
            label += (is_p_core[cpu] != 0) ? KTMT(" (P-core)") : KTMT(" (E-core)");
        }
        bool on = (mask_state->get() & (1ULL << cpu)) != 0;
        checks.push_back(
            ktui::Checkbox(std::move(label))
                .checked(on)
                .on_change([mask_state, syncing, cpu](bool checked) {
                    if (*syncing) return;
                    uint64_t m = mask_state->get();
                    if (checked) m |= (1ULL << cpu);
                    else m &= ~(1ULL << cpu);
                    *syncing = true;
                    mask_state->set(m);
                    *syncing = false;
                })
                .bind(*mask_state, [syncing, cpu](ktui::RenderCheckbox& cb, uint64_t m) {
                    const bool want = (m & (1ULL << cpu)) != 0;
                    if (cb.checked() != want) {
                        *syncing = true;
                        cb.set_checked(want);
                        *syncing = false;
                    }
                })
        );
    }

    std::vector<ktui::WidgetPtr> quick_btns;
    quick_btns.push_back(
        ktui::Button(KTMT("All processors"))
            .variant(ktui::ButtonVariant::Subtle)
            .on_click([mask_state, sys_mask]() { mask_state->set(sys_mask); })
    );
    if (hybrid_cpu && p_mask != 0 && e_mask != 0) {
        quick_btns.push_back(
            ktui::Button(KTMT("P-cores only (performance)"))
                .variant(ktui::ButtonVariant::Subtle)
                .on_click([mask_state, p_mask]() { mask_state->set(p_mask); })
        );
        quick_btns.push_back(
            ktui::Button(KTMT("E-cores only (efficiency)"))
                .variant(ktui::ButtonVariant::Subtle)
                .on_click([mask_state, e_mask]() { mask_state->set(e_mask); })
        );
    }

    const std::string rule_key = ktm::win::to_lower_ascii(proc_name);
    const bool had_rule = (!rule_key.empty() && state.affinity_rules.count(rule_key) > 0);
    auto save_rule_state = std::make_shared<ktui::State<bool>>(had_rule);

    ktui::WidgetPtr body = ktui::VStack {
        ktui::HStack(std::move(quick_btns)).spacing(8.0f),
        ktui::ScrollView {
            ktui::Wrap(std::move(checks))
                .spacing(12.0f)
                .run_spacing(8.0f)
        }.max_height(240.0f).reserve_scrollbar_space(true),
        ktui::Checkbox(KTMT("Save as persistent rule (auto-apply on process restart)"))
            .checked(had_rule)
            .on_change([save_rule_state](bool checked) {
                save_rule_state->set(checked);
            })
    }
    .align_items(ktui::AlignItems::Stretch)
    .spacing(10.0f);

    ktui::ContentDialog(KTMT("Processor affinity - ") + proc_name)
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .close_button(KTMT("Cancel"))
        .width(500.0f)
        .on_result([&state, pid, mask_state, save_rule_state, rule_key, had_rule](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Primary) {
                const uint64_t mask = mask_state->get();
                auto st = ktm::ProcessController::set_affinity(pid, mask);
                notify_status(KTMT("Set affinity"), st);
                if (!rule_key.empty()) {
                    if (save_rule_state->get() && mask != 0) {
                        state.affinity_rules[rule_key] = mask;
                        state.engine.set_affinity_rules(state.affinity_rules);
                        save_ui_config(state);
                    } else if (had_rule && !save_rule_state->get()) {
                        state.affinity_rules.erase(rule_key);
                        state.engine.set_affinity_rules(state.affinity_rules);
                        save_ui_config(state);
                    }
                }
            }
        })
        .show();
}

void show_create_dump_flow(uint32_t pid, const std::string& proc_name) {
    ktui::FileDialogOptions opt;
    opt.title = KTMT("Save process memory dump");
    opt.default_name = proc_name + "_" + std::to_string(pid) + ".dmp";
    opt.filters = {{KTMT("Dump files (*.dmp)"), "*.dmp"}};
    ktui::FileDialog::save_file(opt, [pid](const ktui::FileDialogResult& res) {
        if (!res.accepted) return;
        std::string path = res.first_path();
        if (path.empty()) return;
        auto st = ktm::ProcessController::create_memory_dump(pid, path, true);
        notify_status(KTMT("Create memory dump"), st);
    });
}

bool copy_text_to_clipboard(const std::string& utf8_text) {
    return ktm::platform::copy_text_to_clipboard(utf8_text);
}

void show_process_inspector_dialog(UiAppState& state, uint32_t pid) {
    if (!state.window || !state.snapshot) return;
    const auto* p = ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid);
    if (!p) {
        ktui::Toast(KTMT("The target process has exited")).title(KTMT("Process inspector")).severity(ktui::ToastSeverity::Warning).show();
        return;
    }

    const bool dark = state.is_dark.get();
    const ktui::Color sec_color = dark ? ktui::Color{0.68f, 0.72f, 0.78f, 1.0f}
                                       : ktui::Color{0.35f, 0.38f, 0.44f, 1.0f};

    std::string img_path = p->image_path;
    std::string cmd_line = p->command_line;

    auto make_kv = [&](const char* k, const std::string& v) -> ktui::WidgetPtr {
        return ktui::HStack {
            ktui::Box {
                ktui::Text(k).font_size(12.0f).color(sec_color)
            }.width(120.0f),
            ktui::Expanded {
                ktui::Text(v.empty() ? "-" : v).font_size(12.0f).tabular_nums(true)
            }
        }.spacing(8.0f).align_items(ktui::AlignItems::FlexStart);
    };

    auto make_expander = [](std::string title,
                            std::string subtitle,
                            bool expanded,
                            std::vector<ktui::WidgetPtr> items) -> ktui::WidgetPtr {
        return ktui::Expander(std::move(title),
            ktui::VStack(std::move(items))
                .align_items(ktui::AlignItems::Stretch)
                .spacing(6.0f))
            .subtitle(std::move(subtitle))
            .expanded(expanded)
            .compact(true)
            .content_padding(8.0f, 12.0f);
    };

    std::vector<ktui::WidgetPtr> basic_rows;
    basic_rows.push_back(make_kv(KTMT("Process name / PID:"), p->name + "  (PID " + std::to_string(p->pid) + KTMT(", Parent PID ") + std::to_string(p->parent_pid) + ")"));
    basic_rows.push_back(make_kv(KTMT("Description / Publisher:"), (p->display_name.empty() ? "-" : p->display_name) + "  |  " + (p->publisher.empty() ? "-" : p->publisher)));
    basic_rows.push_back(make_kv(KTMT("User name / Session:"), (p->user_name.empty() ? "-" : p->user_name) + KTMT("  (Session ") + std::to_string(p->session_id) + ")"));
    basic_rows.push_back(make_kv(KTMT("Architecture / Integrity:"), std::string(arch_label(p->arch)) + "  |  " + integrity_label(p->integrity) +
                                                    KTMT("  |  Elevated: ") + (p->is_elevated ? KTMT("Yes") : KTMT("No")) +
                                                    "  |  DEP: " + (p->dep_enabled ? KTMT("Enabled") : KTMT("Disabled"))));
    basic_rows.push_back(make_kv(KTMT("Status / Efficiency mode:"), std::string(proc_status_label(p->status)) +
                                                    KTMT("  |  Efficiency mode: ") + (p->is_efficiency_mode ? KTMT("On") : KTMT("Off")) +
                                                    KTMT("  |  UAC virtualization: ") + (p->is_uac_virtualized ? KTMT("Enabled") : KTMT("Disabled"))));
    if (!p->package_full_name.empty()) {
        basic_rows.push_back(make_kv(KTMT("Package full name:"), p->package_full_name));
    }

    auto make_kv_copyable = [&](const char* k, const std::string& v, const char* copy_tip) -> ktui::WidgetPtr {
        return ktui::HStack {
            ktui::Box {
                ktui::Text(k).font_size(12.0f).color(sec_color)
            }.width(120.0f),
            ktui::Expanded {
                ktui::Text(v.empty() ? "-" : v).font_size(12.0f).tabular_nums(true)
            },
            ktui::Tooltip(
                copy_tip,
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Subtle)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kCopy)
                    .image_size(13.0f)
                    .height(24.0f)
                    .padding(ktui::EdgeInsets(0.0f, 6.0f))
                    .corner_radius(5.0f)
                    .disabled(v.empty())
                    .on_click([v]() {
                        copy_text_to_clipboard(v);
                    })
            )
        }.spacing(6.0f).align_items(ktui::AlignItems::Center);
    };

    std::vector<ktui::WidgetPtr> image_rows;
    image_rows.push_back(make_kv_copyable(KTMT("Image path:"), img_path, KTMT("Copy image path")));
    image_rows.push_back(make_kv_copyable(KTMT("Command line:"), cmd_line, KTMT("Copy command line")));

    std::vector<ktui::WidgetPtr> mem_rows;
    mem_rows.push_back(make_kv(KTMT("Private working set:"), fmt_bytes(p->private_working_set_bytes) + KTMT("   (Working set: ") + fmt_bytes(p->working_set_bytes) + KTMT(", peak: ") + fmt_bytes(p->peak_working_set_bytes) + ")"));
    mem_rows.push_back(make_kv(KTMT("Commit / Virtual size:"), fmt_bytes(p->commit_bytes) + "  /  " + fmt_bytes(p->virtual_size_bytes)));
    mem_rows.push_back(make_kv(KTMT("Paged / Non-paged pool:"), fmt_bytes(p->paged_pool_bytes) + "  /  " + fmt_bytes(p->non_paged_pool_bytes) + KTMT("   (Page faults: ") + std::to_string(p->page_fault_count) + ")"));

    std::vector<ktui::WidgetPtr> perf_rows;
    perf_rows.push_back(make_kv(KTMT("CPU / CPU time:"), fmt_percent(p->cpu_percent) + KTMT("   (Total: ") + fmt_cpu_time(p->cpu_time_100ns) + KTMT(", base priority: ") + std::to_string(p->base_priority) + ")"));
    perf_rows.push_back(make_kv(KTMT("Threads / Handles:"), std::to_string(p->thread_count) + KTMT(" threads  |  ") + std::to_string(p->handle_count) +
                                                KTMT(" handles  |  GDI: ") + std::to_string(p->gdi_object_count) +
                                                KTMT("  |  USER: ") + std::to_string(p->user_object_count)));
    perf_rows.push_back(make_kv(KTMT("I/O statistics:"), KTMT("Read ") + std::to_string(p->io_read_ops) + KTMT(" ops (") + fmt_bytes(p->io_read_bytes) +
                                                KTMT(")  |  Write ") + std::to_string(p->io_write_ops) + KTMT(" ops (") + fmt_bytes(p->io_write_bytes) + ")"));
    perf_rows.push_back(make_kv(KTMT("Real-time disk / network:"), fmt_rate_mb(p->disk_total_bytes_per_sec) + "  |  " + fmt_net_mbps(p->network_bytes_per_sec * 8.0)));
    perf_rows.push_back(make_kv(KTMT("GPU / VRAM:"), fmt_percent(p->gpu_percent) + KTMT("   (Dedicated: ") + fmt_bytes(p->gpu_dedicated_bytes) +
                                                KTMT(", shared: ") + fmt_bytes(p->gpu_shared_bytes) + ")"));

    std::vector<ktui::WidgetPtr> sections;
    sections.push_back(make_expander(
        KTMT("Basic and security attributes"),
        std::string(arch_label(p->arch)) + "  |  " + integrity_label(p->integrity) +
            (p->is_elevated ? KTMT("  |  Elevated") : ""),
        true,
        std::move(basic_rows)));

    sections.push_back(make_expander(
        KTMT("Image and command line"),
        img_path.empty() ? KTMT("No image path available") : img_path,
        true,
        std::move(image_rows)));

    sections.push_back(make_expander(
        KTMT("Memory details"),
        KTMT("Private working set ") + fmt_bytes(p->private_working_set_bytes) + KTMT("  |  Commit ") + fmt_bytes(p->commit_bytes),
        false,
        std::move(mem_rows)));

    sections.push_back(make_expander(
        KTMT("CPU / Handles / I/O / GPU"),
        "CPU " + fmt_percent(p->cpu_percent) + "  |  " + std::to_string(p->thread_count) +
            KTMT(" threads  |  ") + std::to_string(p->handle_count) + KTMT(" handles"),
        false,
        std::move(perf_rows)));

    if (!p->windows.empty()) {
        std::vector<ktui::WidgetPtr> win_rows;
        const size_t lim = std::min<size_t>(p->windows.size(), 8);
        for (size_t i = 0; i < lim; ++i) {
            char hbuf[32]{};
            std::snprintf(hbuf, sizeof(hbuf), "0x%llX", static_cast<unsigned long long>(p->windows[i].hwnd));
            std::string wdesc = p->windows[i].title.empty() ? KTMT("(Untitled)") : p->windows[i].title;
            if (!p->windows[i].is_responding) wdesc += KTMT(" [Not responding]");
            win_rows.push_back(make_kv(hbuf, wdesc));
        }
        sections.push_back(make_expander(
            KTMT("Visible windows"),
            KTMT("Total ") + std::to_string(p->windows.size()) + KTMT(" windows"),
            false,
            std::move(win_rows)));
    }

    ktui::WidgetPtr body = ktui::ScrollView {
        ktui::VStack(std::move(sections))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(8.0f)
    }.max_height(450.0f).reserve_scrollbar_space(true);

    ktui::ContentDialog(KTMT("Process inspector — ") + p->name + " (PID " + std::to_string(p->pid) + ")")
        .content_widget(std::move(body))
        .close_button(KTMT("Close"))
        .width(620.0f)
        .show();
}

void show_quick_search_overlay(UiAppState& state) {
    if (!state.window) return;

    ktui::WidgetPtr body = ktui::TextBox()
        .bind_two_way(state.search_query);

    ktui::ContentDialog(KTMT("Quick filter (Ctrl+F)"))
        .content_widget(std::move(body))
        .primary_button(KTMT("Done"))
        .secondary_button(KTMT("Clear filter"))
        .close_button(KTMT("Cancel"))
        .width(420.0f)
        .on_result([&state](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Secondary) {
                state.search_query.set("");
            }
        })
        .show();
}

void run_file_lock_check(UiAppState& state, const std::string& raw_path) {
    // 去除首尾空白及资源管理器“复制文件地址”自带的双引号
    size_t b = 0;
    size_t e = raw_path.size();
    while (b < e && (raw_path[b] == ' ' || raw_path[b] == '\t' || raw_path[b] == '\r' || raw_path[b] == '\n' || raw_path[b] == '"')) ++b;
    while (e > b && (raw_path[e - 1] == ' ' || raw_path[e - 1] == '\t' || raw_path[e - 1] == '\r' || raw_path[e - 1] == '\n' || raw_path[e - 1] == '"')) --e;
    std::string path = raw_path.substr(b, e - b);
    state.file_lock_path.set(path);

    if (path.empty()) {
        state.file_lock_pids.clear();
        state.selected_file_lock_pid.set(0);
        state.file_lock_status.set(KTMT("Select or enter a file path and click \"Check now\""));
        state.file_lock_rev.set(state.file_lock_rev.get() + 1);
        return;
    }

    auto lock_res = ktm::SystemController::find_file_locking_pids(path);
    if (!lock_res.ok()) {
        state.file_lock_pids.clear();
        state.selected_file_lock_pid.set(0);
        state.file_lock_status.set(std::string(KTMT("Check failed: ")) + lock_res.status.message);
        state.file_lock_rev.set(state.file_lock_rev.get() + 1);
        notify_status(KTMT("File lock inspector"), lock_res.status);
        return;
    }

    state.file_lock_pids = std::move(lock_res.value);
    state.selected_file_lock_pid.set(state.file_lock_pids.empty() ? 0 : state.file_lock_pids.front());
    if (state.file_lock_pids.empty()) {
        state.file_lock_status.set(std::string(KTMT("No process is currently locking this file: ")) + path);
    } else {
        char fbuf[128]{};
        std::snprintf(fbuf, sizeof(fbuf), KTMT("Found %zu locking process(es) for this file"), state.file_lock_pids.size());
        state.file_lock_status.set(fbuf);
    }
    state.file_lock_rev.set(state.file_lock_rev.get() + 1);
}

void show_file_lock_inspector_flow(UiAppState& state) {
    state.nav_selected.set("file_lock");
}

void apply_update_speed(UiAppState& state, int speed_idx) {
    const int idx = std::clamp(speed_idx, 0, 3);
    static constexpr ktm::UpdateSpeed kSpeeds[] = {
        ktm::UpdateSpeed::High,
        ktm::UpdateSpeed::Normal,
        ktm::UpdateSpeed::Low,
        ktm::UpdateSpeed::Paused
    };
    if (idx != 3) {
        state.prev_non_paused_speed_idx = idx;
    } else if (state.update_speed_idx.get() != 3) {
        state.prev_non_paused_speed_idx = std::clamp(state.update_speed_idx.get(), 0, 2);
    }
    state.update_speed_idx.set(idx);
    state.update_speed_atomic.store(idx, std::memory_order_release);
    state.engine.set_update_speed(kSpeeds[idx]);
}

void toggle_pause_update_speed(UiAppState& state) {
    if (state.update_speed_idx.get() == 3) {
        apply_update_speed(state, std::clamp(state.prev_non_paused_speed_idx, 0, 2));
    } else {
        apply_update_speed(state, 3);
    }
}

size_t history_window_points_for_span(const UiAppState& state, int span_sec, size_t max_points) {
    const int speed_idx = state.update_speed_idx.get();
    const int effective_speed = (speed_idx == 3) ? state.prev_non_paused_speed_idx : speed_idx;
    const double tick = (effective_speed == 0) ? 0.5 : ((effective_speed == 2) ? 2.0 : 1.0);
    const double span = static_cast<double>(span_sec);
    size_t pts = static_cast<size_t>(std::llround(span / tick));
    if (pts < 2) pts = 2;
    if (pts > max_points) pts = max_points;
    return pts;
}

size_t history_window_points(const UiAppState& state) {
    return history_window_points_for_span(state, state.chart_time_span_sec.get(), ktm::kPerfHistoryCapacity);
}

size_t monitor_history_window_points(const UiAppState& state) {
    return history_window_points_for_span(state, state.monitor_time_span_sec.get(), kMonitorHistoryCapacity);
}

std::vector<float> history_window(const std::vector<float>& src, size_t n) {
    if (n == 0) return {};
    std::vector<float> out(n, 0.0f);
    const size_t take = (n < src.size()) ? n : src.size();
    const size_t src_off = src.size() - take;
    const size_t dst_off = n - take;
    for (size_t i = 0; i < take; ++i) {
        float v = src[src_off + i];
        if (!std::isfinite(v) || v < 0.0f) v = 0.0f;
        else if (v > 1e9f) v = 1e9f;
        out[dst_off + i] = v;
    }
    return out;
}

std::string time_span_label(int seconds) {
    for (int i = 0; i < kTimeSpanOptionCount; ++i) {
        if (kTimeSpanOptions[i].seconds == seconds) {
            return KTMT(kTimeSpanOptions[i].label);
        }
    }
    return format_duration_short(seconds);
}

std::string format_duration_short(int seconds) {
    if (seconds < 0) seconds = 0;
    char buf[80]{};
    if (seconds < 60) {
        std::snprintf(buf, sizeof(buf), KTMT("%d seconds"), seconds);
        return std::string(buf);
    }
    const int mins = seconds / 60;
    const int rem = seconds % 60;
    if (rem == 0) {
        if (mins == 1) return KTMT("1 minute");
        std::snprintf(buf, sizeof(buf), KTMT("%d minutes"), mins);
        return std::string(buf);
    }
    std::snprintf(buf, sizeof(buf), KTMT("%d m %d s"), mins, rem);
    return std::string(buf);
}

std::string format_duration_ago(int seconds) {
    if (seconds <= 0) return KTMT("Now");
    char buf[80]{};
    if (seconds < 60) {
        std::snprintf(buf, sizeof(buf), KTMT("%d s ago"), seconds);
        return std::string(buf);
    }
    const int mins = seconds / 60;
    const int rem = seconds % 60;
    if (rem == 0) {
        std::snprintf(buf, sizeof(buf), KTMT("%d min ago"), mins);
        return std::string(buf);
    }
    std::snprintf(buf, sizeof(buf), KTMT("%d m %d s ago"), mins, rem);
    return std::string(buf);
}

ktui::MenuFlyoutItem make_time_span_submenu(UiAppState& state, ktui::State<int>& target, int max_seconds) {
    const int cur = target.get();
    std::vector<ktui::MenuFlyoutItem> items;
    items.reserve(kTimeSpanOptionCount);
    for (int i = 0; i < kTimeSpanOptionCount; ++i) {
        const int sec = kTimeSpanOptions[i].seconds;
        if (sec > max_seconds) continue;
        items.push_back(
            ktui::MenuFlyoutItem(KTMT(kTimeSpanOptions[i].label))
                .radio(true)
                .checked(cur == sec)
                .on_click([state_ptr = &state, target_ptr = &target, sec]() {
                    if (target_ptr->get() == sec) return;
                    target_ptr->set(sec);
                    clear_chart_inspect(*state_ptr);
                    chart_scroll_tracks_clear();
                    state_ptr->rev.set(state_ptr->rev.get() + 1);
                    save_ui_config(*state_ptr);
                }));
    }
    return ktui::MenuFlyoutItem(KTMT("Time span"))
        .svg(menu_icons::kSpeed)
        .sub_items(std::move(items));
}

void ensure_system_fonts(UiAppState& state) {
    if (state.system_fonts_loaded) return;
    state.system_fonts = enumerate_system_font_families();
    state.system_fonts_loaded = true;
    state.font_family_idx.set(font_family_index_for(state, state.active_font_family));
}

int font_family_index_for(UiAppState& state, const std::string& family) {
    if (family.empty()) return 0;
    ensure_system_fonts(state);
    for (int i = 0; i < static_cast<int>(state.system_fonts.size()); ++i) {
        if (state.system_fonts[static_cast<size_t>(i)] == family) return i + 1;
    }
    // 配置文件中的字体不在当前枚举结果里时仍然保留它，避免选中项丢失
    auto it = std::upper_bound(
        state.system_fonts.begin(), state.system_fonts.end(), family,
        [](const std::string& value, const std::string& elem) {
            return ktm::win::compare_strings_native(value, elem) < 0;
        });
    const int index = static_cast<int>(it - state.system_fonts.begin()) + 1;
    state.system_fonts.insert(it, family);
    return index;
}

std::string font_family_for_index(const UiAppState& state, int idx) {
    if (idx <= 0 || idx > static_cast<int>(state.system_fonts.size())) return {};
    return state.system_fonts[static_cast<size_t>(idx - 1)];
}

void apply_font_family(UiAppState& state, int idx) {
    const int max_idx = static_cast<int>(state.system_fonts.size());
    idx = std::clamp(idx, 0, max_idx);
    state.active_font_family = font_family_for_index(state, idx);
    kernetile::text::set_default_font_family(state.active_font_family);
    if (state.window) {
        // 字体度量发生变化，需整棵树重新排版（仅标根节点会因约束未变而跳过脏子树）
        mark_subtree_needs_layout(state.window->root_render_box());
        state.window->request_redraw();
    }
}

void apply_font_size(UiAppState& state, double size) {
    const float clamped = std::clamp(static_cast<float>(size), kMinFontSize, kMaxFontSize);
    kernetile::text::set_global_font_scale(clamped / kBaseFontSize);
    if (state.window) {
        mark_subtree_needs_layout(state.window->root_render_box());
        state.window->request_redraw();
    }
}

void apply_font_weight(UiAppState& state, int idx) {
    idx = std::clamp(idx, 0, kFontWeightOptionCount - 1);
    kernetile::text::set_global_font_weight(kFontWeightOptions[idx].weight);
    if (state.window) {
        mark_subtree_needs_layout(state.window->root_render_box());
        state.window->request_redraw();
    }
}

namespace {

bool query_system_prefers_dark() noexcept {
    return ktm::platform::system_prefers_dark_theme();
}

bool resolve_theme_is_dark(int theme_mode) noexcept {
    const int m = std::clamp(theme_mode, 0, 2);
    if (m == 0) return query_system_prefers_dark();
    return m == 2;
}

} // namespace

void apply_theme_mode(UiAppState& state, int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    state.theme_mode.set(clamped);
    const bool dark = resolve_theme_is_dark(clamped);
    state.is_dark.set(dark);
    if (state.app) {
        state.app->set_theme(dark ? ktui::Theme::dark() : ktui::Theme::light());
    }
}

void apply_ui_density(UiAppState& state, int density) noexcept {
    const int clamped = std::clamp(density, 0, 2);
    // Scale the entire UI uniformly across Compact / Normal / Comfortable so every control
    // (NavigationView, SettingsCard, buttons, inputs, tabs, etc.) responds to density changes.
    // Keep Normal density at 1.00x so 100%/200% Windows DPI hits 1:1 pixel-aligned glyph rasterization.
    static constexpr float kUiScales[3] = {0.92f, 1.00f, 1.12f};
    ktui::Window::set_global_ui_scale(kUiScales[clamped]);
    // Tie context menu scale directly to interface density (Compact / Normal / Comfortable)
    static constexpr float kMenuScales[3] = {0.85f, 1.0f, 1.15f};
    ktui::MenuFlyout::set_scale(kMenuScales[clamped]);
    state.menu_scale_idx.set(clamped);
    if (state.window) {
        mark_subtree_needs_layout(state.window->root_render_box());
        state.window->request_redraw();
    }
}

float density_row_height(const UiAppState& state) noexcept {
    static constexpr float kRowHeights[3] = {
        24.0f, // 0 = Compact (Win11 native Task Manager density, keeps full crisp font)
        30.0f, // 1 = Normal
        36.0f  // 2 = Comfortable
    };
    return kRowHeights[std::clamp(state.ui_density.get(), 0, 2)];
}

void release_inactive_page_caches(UiAppState& state, const std::string& active_page_id) {
    if (active_page_id != "processes") {
        if (state.proc_row_icons) state.proc_row_icons->clear();
        state.proc_row_pids.clear();
        state.proc_row_pids.shrink_to_fit();
    }
    if (active_page_id != "details") {
        if (state.detail_row_icons) state.detail_row_icons->clear();
        state.detail_row_pids.clear();
        state.detail_row_pids.shrink_to_fit();
    }
    if (active_page_id != "app_history") {
        if (state.app_history_row_icons) state.app_history_row_icons->clear();
    }
    if (active_page_id != "startup") {
        if (state.startup_row_icons) state.startup_row_icons->clear();
        state.startup_sorted_items.clear();
        state.startup_sorted_items.shrink_to_fit();
    }
    if (active_page_id != "users") {
        if (state.user_row_icons) state.user_row_icons->clear();
        state.user_row_pids.clear();
        state.user_row_pids.shrink_to_fit();
        state.user_row_sessions.clear();
        state.user_row_sessions.shrink_to_fit();
    }
    if (active_page_id != "services") {
        if (state.service_row_icons) state.service_row_icons->clear();
        state.service_row_names.clear();
        state.service_row_names.shrink_to_fit();
        state.service_row_pids.clear();
        state.service_row_pids.shrink_to_fit();
    }
    if (active_page_id != "connections") {
        if (state.conn_row_icons) state.conn_row_icons->clear();
        state.conn_sorted_items.clear();
        state.conn_sorted_items.shrink_to_fit();
    }
    if (active_page_id != "file_lock") {
        if (state.file_lock_row_icons) state.file_lock_row_icons->clear();
        state.file_lock_pids.clear();
        state.file_lock_pids.shrink_to_fit();
    }
    if (state.engine.icon_cache().cached_count() > 512) {
        state.engine.icon_cache().clear();
    }
}

void trim_process_memory(UiAppState& state, bool deep_tray_release) {
    release_inactive_page_caches(state, "");
    if (deep_tray_release) {
        state.engine.icon_cache().clear();
        state.system_fonts.clear();
        state.system_fonts.shrink_to_fit();
        state.system_fonts_loaded = false;
        state.snapshot.reset();
    }
    ktm::platform::trim_current_process_memory();
}

void apply_menu_scale(UiAppState& state, int idx) noexcept {
    static constexpr float kMenuScales[] = {0.85f, 1.0f, 1.15f, 1.3f};
    (void)state;
    ktui::MenuFlyout::set_scale(kMenuScales[std::clamp(idx, 0, 3)]);
}

int visible_nav_page_count(const UiAppState& state) noexcept {
    int count = 0;
    for (int i = 0; i < kNavPageCount; ++i) {
        if (state.nav_page_visible[i].get()) ++count;
    }
    return count;
}

int first_visible_nav_page_idx(const UiAppState& state) noexcept {
    for (int i = 0; i < kNavPageCount; ++i) {
        if (state.nav_page_visible[i].get()) return i;
    }
    return 0;
}

void set_nav_item_visibility(UiAppState& state, int idx, bool on) {
    if (idx < 0 || idx >= kNavToggleItemCount) return;
    const bool is_page_item = (idx < kNavPageCount);
    state.nav_page_visible[idx].set(on);
    if (is_page_item && !on) {
        if (visible_nav_page_count(state) == 0) {
            state.nav_page_visible[idx].set(true);
            return;
        }
        const int fallback_idx = first_visible_nav_page_idx(state);
        if (state.default_page_idx.get() == idx) {
            state.default_page_idx.set(fallback_idx);
        }
        if (state.nav_selected.get() == kNavVisibilitySpecs[idx].id) {
            state.nav_selected.set(kNavVisibilitySpecs[fallback_idx].id);
        }
        if (state.last_real_nav_id == kNavVisibilitySpecs[idx].id) {
            state.last_real_nav_id = kNavVisibilitySpecs[fallback_idx].id;
        }
    }
    state.nav_menu_rev.set(state.nav_menu_rev.get() + 1);
    save_ui_config(state);
}

void load_ui_config(UiAppState& state) {
    ktm::AppConfig cfg = ktm::AppConfig::load(state.config_path);
    state.theme_mode.set(std::clamp(cfg.theme_mode, 0, 2));
    state.is_dark.set(resolve_theme_is_dark(state.theme_mode.get()));
    state.backdrop_idx.set(cfg.backdrop_idx);
    const int loaded_speed = (cfg.update_speed_idx == 3) ? 1 : cfg.update_speed_idx;
    state.update_speed_idx.set(loaded_speed);
    state.prev_non_paused_speed_idx = loaded_speed;
    state.byte_unit_idx.set(cfg.byte_unit_idx);
    set_byte_unit_mode(cfg.byte_unit_idx);

    state.language_idx.set(std::clamp(cfg.language_idx, 0, ktm::i18n::kLanguageCount - 1));
    ktm::i18n::set_language(static_cast<ktm::i18n::Language>(state.language_idx.get()));

    for (int i = 0; i < kNavToggleItemCount; ++i) {
        bool vis = true;
        for (const auto& hidden : cfg.hidden_nav_pages) {
            if (hidden == kNavVisibilitySpecs[i].id) {
                vis = false;
                break;
            }
        }
        state.nav_page_visible[i].set(vis);
    }
    if (visible_nav_page_count(state) == 0) {
        state.nav_page_visible[0].set(true);
    }

    int def_idx = 0;
    for (int i = 0; i < kNavPageCount; ++i) {
        if (cfg.default_page == kNavVisibilitySpecs[i].id) {
            def_idx = i;
            break;
        }
    }
    if (!state.nav_page_visible[def_idx].get()) {
        def_idx = first_visible_nav_page_idx(state);
    }
    state.default_page_idx.set(def_idx);
    state.nav_selected.set(kNavVisibilitySpecs[def_idx].id);
    state.last_real_nav_id = kNavVisibilitySpecs[def_idx].id;
    state.nav_pane_open = cfg.nav_pane_open;

    state.always_on_top.set(cfg.always_on_top);
    state.minimize_to_tray.set(cfg.minimize_to_tray);
    state.tray_metric_mode.set(std::clamp(cfg.tray_metric_mode, 0, 5));
    state.auto_elevate_on_startup.set(cfg.auto_elevate_on_startup);

    state.auto_check_updates.set(cfg.auto_check_updates);
    state.update_behavior.set(std::clamp(cfg.update_behavior, 0, 2));
    state.update_mirror_mode.set(std::clamp(cfg.update_mirror_mode, 0, 3));
    state.update_mirror_custom_url.set(cfg.update_mirror_custom_url);
    state.update_proxy_url.set(cfg.update_proxy_url);
    state.skipped_update_version = cfg.skipped_update_version;
    state.hardware_acceleration.set(cfg.hardware_acceleration);
    ktui::Application::set_hardware_acceleration_enabled(cfg.hardware_acceleration);
    state.ui_density.set(std::clamp(cfg.ui_density, 0, 2));
    apply_ui_density(state, state.ui_density.get());
    state.animation_mode.set(std::clamp(cfg.animation_mode, 0, 2));
    state.pointer_reveal_enabled.set(cfg.pointer_reveal_enabled);
    apply_motion_settings(state.animation_mode.get(), state.pointer_reveal_enabled.get());

    // 启动阶段直接应用已保存字体族，延迟到首次打开「设置」页时再枚举全系统字体列表
    state.active_font_family = cfg.font_family;
    state.font_family_idx.set(0);
    kernetile::text::set_default_font_family(state.active_font_family);
    state.font_size.set(static_cast<double>(std::clamp(cfg.font_size, kMinFontSize, kMaxFontSize)));
    apply_font_size(state, state.font_size.get());
    state.font_weight_idx.set(std::clamp(cfg.font_weight_idx, 0, kFontWeightOptionCount - 1));
    apply_font_weight(state, state.font_weight_idx.get());

    state.proc_view_mode.set(cfg.proc_view_mode);
    state.hide_system_processes.set(cfg.hide_system_processes);
    state.affinity_rules = cfg.affinity_rules;
    state.engine.set_affinity_rules(state.affinity_rules);
    state.cpu_show_logical_cores.set(cfg.cpu_show_logical_cores);
    state.cpu_show_kernel_times.set(cfg.cpu_show_kernel_times);
    state.show_virtual_network_adapters.set(cfg.show_virtual_network_adapters);
    state.highlight_unsigned_processes.set(cfg.highlight_unsigned_processes);
    for (size_t i = 0; i < static_cast<size_t>(kPerfColorCount) && i < cfg.perf_colors.size(); ++i) {
        state.perf_colors[i] = cfg.perf_colors[i] & 0xFFFFFFu;
    }
    set_perf_metric_colors(state.perf_colors);
    state.gpu_view_mode.set(cfg.gpu_view_mode);
    if (!cfg.gpu_focus_engine.empty()) {
        state.gpu_focus_engine.set(cfg.gpu_focus_engine);
    }
    {
        auto valid_span = [](int value, int max_seconds) {
            for (int i = 0; i < kTimeSpanOptionCount; ++i) {
                if (kTimeSpanOptions[i].seconds == value && value <= max_seconds) {
                    return value;
                }
            }
            return 60;
        };
        state.chart_time_span_sec.set(valid_span(cfg.perf_time_span_sec, 900));
        state.monitor_time_span_sec.set(valid_span(cfg.monitor_time_span_sec, 1800));
    }
    if (!cfg.perf_selected.empty()) {
        state.perf_selected.set(cfg.perf_selected);
    }
    state.perf_sidebar_order = cfg.perf_sidebar_order;
    state.perf_sidebar_width.set(cfg.perf_sidebar_width);
    state.startup_pivot_idx.set(std::clamp(cfg.startup_pivot_idx, 0, 6));
    state.settings_pivot_idx.set(std::clamp(cfg.settings_pivot_idx, 0, 4));
    state.app_history_reset_time_ft = cfg.app_history_reset_time_ft;
    state.engine.set_app_history_reset_time_ft(cfg.app_history_reset_time_ft);

    state.saved_normal_width = std::clamp(cfg.window_width, 540.0f, 3840.0f);
    state.saved_normal_height = std::clamp(cfg.window_height, 440.0f, 2160.0f);
    state.saved_window_x = cfg.window_x;
    state.saved_window_y = cfg.window_y;
    state.has_saved_window_pos = cfg.has_window_pos;
    state.saved_window_maximized = cfg.window_maximized;

    if (!cfg.proc_visible_cols.empty()) {
        state.proc_visible_cols.clear();
        state.proc_visible_cols.reserve(cfg.proc_visible_cols.size());
        for (int v : cfg.proc_visible_cols) {
            state.proc_visible_cols.push_back(v != 0);
        }
    }
    if (!cfg.proc_col_widths.empty()) {
        state.proc_col_widths = std::move(cfg.proc_col_widths);
    }
    state.proc_sort_col = cfg.proc_sort_col;
    state.proc_sort_dir = cfg.proc_sort_dir;

    if (!cfg.detail_visible_cols.empty()) {
        state.detail_visible_cols.clear();
        state.detail_visible_cols.reserve(cfg.detail_visible_cols.size());
        for (int v : cfg.detail_visible_cols) {
            state.detail_visible_cols.push_back(v != 0);
        }
    }
    if (!cfg.detail_col_widths.empty()) {
        state.detail_col_widths = std::move(cfg.detail_col_widths);
    }
    state.detail_sort_col = cfg.detail_sort_col;
    state.detail_sort_dir = cfg.detail_sort_dir;
}

void save_ui_config(UiAppState& state) {
    if (state.config_read_only) return;
    ktm::AppConfig cfg;
    cfg.theme_mode = std::clamp(state.theme_mode.get(), 0, 2);
    cfg.is_dark = state.is_dark.get();
    cfg.backdrop_idx = state.backdrop_idx.get();
    cfg.ui_density = std::clamp(state.ui_density.get(), 0, 2);
    cfg.menu_scale_idx = std::clamp(state.menu_scale_idx.get(), 0, 3);
    cfg.hardware_acceleration = state.hardware_acceleration.get();
    cfg.animation_mode = std::clamp(state.animation_mode.get(), 0, 2);
    cfg.pointer_reveal_enabled = state.pointer_reveal_enabled.get();
    cfg.update_speed_idx = state.update_speed_idx.get();
    cfg.byte_unit_idx = state.byte_unit_idx.get();
    cfg.language_idx = std::clamp(state.language_idx.get(), 0, ktm::i18n::kLanguageCount - 1);

    const int def_idx = std::clamp(state.default_page_idx.get(), 0, kNavPageCount - 1);
    cfg.default_page = kNavVisibilitySpecs[def_idx].id;
    cfg.nav_pane_open = state.nav_pane_open;
    cfg.hidden_nav_pages.clear();
    for (int i = 0; i < kNavToggleItemCount; ++i) {
        if (!state.nav_page_visible[i].get()) {
            cfg.hidden_nav_pages.emplace_back(kNavVisibilitySpecs[i].id);
        }
    }

    cfg.always_on_top = state.always_on_top.get();
    cfg.minimize_to_tray = state.minimize_to_tray.get();
    cfg.tray_metric_mode = std::clamp(state.tray_metric_mode.get(), 0, 5);
    cfg.auto_elevate_on_startup = state.auto_elevate_on_startup.get();

    cfg.auto_check_updates = state.auto_check_updates.get();
    cfg.update_behavior = std::clamp(state.update_behavior.get(), 0, 2);
    cfg.update_mirror_mode = std::clamp(state.update_mirror_mode.get(), 0, 3);
    cfg.update_mirror_custom_url = state.update_mirror_custom_url.get();
    cfg.update_proxy_url = state.update_proxy_url.get();
    cfg.skipped_update_version = state.skipped_update_version;

    if (state.system_fonts_loaded) {
        const int font_family_idx =
            std::clamp(state.font_family_idx.get(), 0, static_cast<int>(state.system_fonts.size()));
        cfg.font_family = font_family_for_index(state, font_family_idx);
    } else {
        cfg.font_family = state.active_font_family;
    }
    cfg.font_size = static_cast<float>(
        std::clamp(state.font_size.get(), static_cast<double>(kMinFontSize), static_cast<double>(kMaxFontSize)));
    cfg.font_weight_idx = std::clamp(state.font_weight_idx.get(), 0, kFontWeightOptionCount - 1);

    cfg.proc_view_mode = state.proc_view_mode.get();
    cfg.hide_system_processes = state.hide_system_processes.get();
    cfg.affinity_rules = state.affinity_rules;
    cfg.cpu_show_logical_cores = state.cpu_show_logical_cores.get();
    cfg.cpu_show_kernel_times = state.cpu_show_kernel_times.get();
    cfg.show_virtual_network_adapters = state.show_virtual_network_adapters.get();
    cfg.highlight_unsigned_processes = state.highlight_unsigned_processes.get();
    set_perf_metric_colors(state.perf_colors);
    cfg.perf_colors.assign(state.perf_colors.begin(), state.perf_colors.end());
    cfg.gpu_view_mode = state.gpu_view_mode.get();
    cfg.gpu_focus_engine = state.gpu_focus_engine.get();
    cfg.perf_time_span_sec = state.chart_time_span_sec.get();
    cfg.monitor_time_span_sec = state.monitor_time_span_sec.get();
    cfg.perf_selected = state.perf_selected.get();
    cfg.perf_sidebar_order = state.perf_sidebar_order;
    cfg.perf_sidebar_width = state.perf_sidebar_width.get();
    cfg.startup_pivot_idx = std::clamp(state.startup_pivot_idx.get(), 0, 6);
    cfg.settings_pivot_idx = std::clamp(state.settings_pivot_idx.get(), 0, 4);
    cfg.app_history_reset_time_ft = state.app_history_reset_time_ft;

    if (state.window) {
#if defined(_WIN32)
        HWND hwnd = state.window->platform_window()
            ? static_cast<HWND>(state.window->platform_window()->get_native_handle())
            : nullptr;
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (hwnd && ::GetWindowPlacement(hwnd, &wp)) {
            state.saved_window_maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
            const RECT& rc = wp.rcNormalPosition;
            const int phys_w = rc.right - rc.left;
            const int phys_h = rc.bottom - rc.top;
            const UINT dpi = ::GetDpiForWindow(hwnd);
            const float dpi_s = (dpi >= 96u) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
            const float log_w = static_cast<float>(phys_w) / dpi_s;
            const float log_h = static_cast<float>(phys_h) / dpi_s;
            if (log_w >= 400.0f && log_h >= 360.0f) {
                state.saved_normal_width = std::clamp(log_w, 540.0f, 3840.0f);
                state.saved_normal_height = std::clamp(log_h, 440.0f, 2160.0f);
                state.saved_window_x = rc.left;
                state.saved_window_y = rc.top;
                state.has_saved_window_pos = true;
            }
        } else
#endif
        {
            const auto sz = state.window->size();
            if (sz.x >= 500.0f && sz.y >= 400.0f) {
                state.saved_normal_width = sz.x;
                state.saved_normal_height = sz.y;
            }
        }
    }
    cfg.window_width = state.saved_normal_width;
    cfg.window_height = state.saved_normal_height;
    cfg.window_x = state.saved_window_x;
    cfg.window_y = state.saved_window_y;
    cfg.has_window_pos = state.has_saved_window_pos;
    cfg.window_maximized = state.saved_window_maximized;

    cfg.proc_visible_cols.reserve(state.proc_visible_cols.size());
    for (bool b : state.proc_visible_cols) {
        cfg.proc_visible_cols.push_back(b ? 1 : 0);
    }
    cfg.proc_col_widths = state.proc_col_widths;
    cfg.proc_sort_col = state.proc_sort_col;
    cfg.proc_sort_dir = state.proc_sort_dir;

    cfg.detail_visible_cols.reserve(state.detail_visible_cols.size());
    for (bool b : state.detail_visible_cols) {
        cfg.detail_visible_cols.push_back(b ? 1 : 0);
    }
    cfg.detail_col_widths = state.detail_col_widths;
    cfg.detail_sort_col = state.detail_sort_col;
    cfg.detail_sort_dir = state.detail_sort_dir;

    ktm::AppConfig::save(cfg, state.config_path);
}

ktm::UpdateProxyConfig current_update_proxy_config(const UiAppState& state) {
    ktm::UpdateProxyConfig cfg;
    cfg.mirror_mode = static_cast<ktm::UpdateMirrorMode>(std::clamp(state.update_mirror_mode.get(), 0, 3));
    cfg.custom_mirror_url = state.update_mirror_custom_url.get();
    cfg.proxy_url = state.update_proxy_url.get();
    return cfg;
}

void cancel_update_operation(UiAppState& state) {
    if (state.update_cancel) {
        state.update_cancel->store(true, std::memory_order_relaxed);
    }
}

void apply_downloaded_update(UiAppState& state) {
    if (state.downloaded_update_path.empty()) return;
    save_ui_config(state);
    std::string err;
    if (!ktm::Updater::launch_apply_update(state.downloaded_update_path, &err)) {
        state.update_stage.set(6);
        state.update_status_text.set(err.empty() ? KTMT("Failed to launch updater process") : err);
        return;
    }
    state.force_quitting = true;
    ktm::win32_tray::release_single_instance_mutex();
    if (state.app) {
        state.app->quit(0);
    }
}

void start_download_update(const std::shared_ptr<UiAppState>& state, bool auto_install_when_ready) {
#if !defined(_WIN32)
    (void)state;
    (void)auto_install_when_ready;
    return;
#else
    if (!state || !state->app || state->latest_release.download_url.empty()) return;
    if (state->update_busy->exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    state->update_cancel->store(false, std::memory_order_relaxed);
    state->update_stage.set(4);
    state->update_progress.set(0.0f);
    state->update_progress_indeterminate.set(state->latest_release.asset_size == 0);
    const std::string init_dl_msg = std::string(KTMT("Downloading update")) + " " + state->latest_release.tag_name + "...";
    state->update_status_text.set(init_dl_msg);
    if (state->update_banner_open.get()) {
        state->update_banner_title.set(KTMT("Downloading update"));
        state->update_banner_message.set(init_dl_msg);
    }

    const ktm::UpdateReleaseInfo release = state->latest_release;
    const ktm::UpdateProxyConfig proxy_cfg = current_update_proxy_config(*state);
    auto busy = state->update_busy;
    auto cancel = state->update_cancel;
    std::weak_ptr<UiAppState> weak_state = state;

    std::thread([weak_state, release, proxy_cfg, auto_install_when_ready, busy, cancel]() {
        const auto dl_start = std::chrono::steady_clock::now();
        auto last_post = dl_start - std::chrono::milliseconds(200);
        auto on_progress = [weak_state, dl_start, &last_post](uint64_t dl, uint64_t total) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_post < std::chrono::milliseconds(120) && (total == 0 || dl < total)) {
                return;
            }
            last_post = now;
            const double elapsed_sec = std::max(0.1, std::chrono::duration<double>(now - dl_start).count());
            const uint64_t bps = static_cast<uint64_t>(static_cast<double>(dl) / elapsed_sec);
            const float pct = (total > 0) ? std::clamp(static_cast<float>(dl) / static_cast<float>(total), 0.0f, 1.0f) : 0.0f;
            if (auto st_post = weak_state.lock()) {
                st_post->post_to_ui([weak_state, dl, total, pct, bps]() {
                    auto st = weak_state.lock();
                    if (!st) return;
                    st->update_progress_indeterminate.set(total == 0);
                    st->update_progress.set(pct);
                    const std::string speed_str = fmt_bytes(bps) + "/s";
                    char buf[192]{};
                    if (total > 0) {
                        std::snprintf(buf, sizeof(buf), "%s %.0f%% (%s / %s · %s)",
                                      KTMT("Downloading update"),
                                      static_cast<double>(pct * 100.0f),
                                      fmt_bytes(dl).c_str(),
                                      fmt_bytes(total).c_str(),
                                      speed_str.c_str());
                    } else {
                        std::snprintf(buf, sizeof(buf), "%s (%s · %s)",
                                      KTMT("Downloading update"),
                                      fmt_bytes(dl).c_str(),
                                      speed_str.c_str());
                    }
                    st->update_status_text.set(buf);
                    if (st->update_banner_open.get()) {
                        st->update_banner_message.set(buf);
                    }
                });
            }
        };

        ktm::UpdateDownloadResult res = ktm::Updater::download_release(release, proxy_cfg, on_progress, cancel.get());
        busy->store(false, std::memory_order_release);

        if (auto st_post = weak_state.lock()) {
            st_post->post_to_ui([weak_state, release, res, auto_install_when_ready]() {
                auto st = weak_state.lock();
                if (!st) return;
                st->update_progress_indeterminate.set(false);
                if (!res.ok) {
                    st->update_stage.set(6);
                    const std::string err_msg = res.error_message.empty() ? KTMT("Failed to download update package") : res.error_message;
                    st->update_status_text.set(err_msg);
                    if (st->update_banner_open.get()) {
                        st->update_banner_title.set(KTMT("Update failed"));
                        st->update_banner_message.set(err_msg);
                    }
                    return;
                }

                st->downloaded_update_path = res.local_file_path;
                st->update_progress.set(1.0f);
                st->update_stage.set(5);
                std::string status = std::string(KTMT("Update ready to install")) + ": " + release.tag_name;
                if (res.verified_sha256) {
                    status += " (SHA-256 ";
                    status += KTMT("Verified");
                    status += ")";
                }
                st->update_status_text.set(status);

                st->update_banner_title.set(KTMT("Update ready"));
                st->update_banner_message.set(std::string(KTMT("New version downloaded and verified")) + ": " + release.tag_name);
                st->update_banner_action_text.set(KTMT("Restart to update"));
                st->update_banner_open.set(true);

                if (st->on_tray_notify) {
                    st->on_tray_notify(KTMT("Update ready"),
                                       std::string(KTMT("New version downloaded and verified")) + ": " + release.tag_name);
                }

                if (auto_install_when_ready) {
                    apply_downloaded_update(*st);
                }
            });
        }
    }).detach();
#endif
}

void start_check_for_updates(const std::shared_ptr<UiAppState>& state, bool manual) {
#if !defined(_WIN32)
    if (!state) return;
    state->update_stage.set(2);
    state->update_status_text.set(std::string(KTMT("Already up to date")) + " (v" + ktm::Updater::current_version() + ")");
    (void)manual;
    return;
#else
    if (!state || !state->app) return;
    if (state->update_busy->exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    state->update_cancel->store(false, std::memory_order_relaxed);
    state->update_stage.set(1);
    state->update_progress.set(0.0f);
    state->update_status_text.set(KTMT("Checking for updates..."));

    const ktm::UpdateProxyConfig proxy_cfg = current_update_proxy_config(*state);
    auto busy = state->update_busy;
    auto cancel = state->update_cancel;
    std::weak_ptr<UiAppState> weak_state = state;

    std::thread([weak_state, proxy_cfg, manual, busy, cancel]() {
        ktm::UpdateCheckResult res = ktm::Updater::check_for_updates(proxy_cfg, cancel.get());
        busy->store(false, std::memory_order_release);

        if (auto st_post = weak_state.lock()) {
            st_post->post_to_ui([weak_state, res, manual]() {
                auto st = weak_state.lock();
                if (!st) return;

                if (!res.ok) {
                    st->update_stage.set(6);
                    st->update_release_notes.set("");
                    st->update_status_text.set(res.error_message);
                    return;
                }

                st->latest_release = res.release;
                std::string normalized_notes;
                normalized_notes.reserve(res.release.release_notes.size());
                for (char ch : res.release.release_notes) {
                    if (ch != '\r') normalized_notes.push_back(ch);
                }
                st->update_release_notes.set(std::move(normalized_notes));

                if (!res.has_update) {
                    st->update_stage.set(2);
                    st->update_status_text.set(std::string(KTMT("You are up to date")) + " (v" + res.current_version + ")");
                    return;
                }

                st->update_stage.set(3);
                std::string status = std::string(KTMT("New version available")) + ": " + res.release.tag_name;
                if (res.used_mirror) {
                    status += " (";
                    status += KTMT("Mirror accelerated");
                    status += ")";
                }
                st->update_status_text.set(status);

                // Respect skipped version on silent background checks
                if (!manual && !st->skipped_update_version.empty() &&
                    st->skipped_update_version == res.release.tag_name) {
                    return;
                }

                const int behavior = std::clamp(st->update_behavior.get(), 0, 2);
                if (!manual && behavior == 1) {
                    // Auto-download & notify when ready
                    start_download_update(st, false);
                    return;
                }
                if (!manual && behavior == 2) {
                    // Auto-download & restart to apply
                    start_download_update(st, true);
                    return;
                }

                // NotifyOnly (or manual check found update): show in-app banner + tray notification
                st->update_banner_title.set(KTMT("Update available"));
                st->update_banner_message.set(std::string(KTMT("New version available")) + ": " + res.release.tag_name);
                st->update_banner_action_text.set(KTMT("Update now"));
                st->update_banner_open.set(true);

                if (st->on_tray_notify) {
                    st->on_tray_notify(KTMT("Update available"),
                                       std::string(KTMT("New version available")) + ": " + res.release.tag_name);
                }
            });
        }
    }).detach();
#endif
}

void show_select_columns_modal(
    UiAppState& state,
    const std::string& title,
    const std::string& description,
    std::vector<std::string> col_titles,
    std::vector<bool>& target_visible_cols,
    uint64_t& cols_rev,
    std::function<void()> ensure_init,
    std::function<void()> reset_defaults) {
    if (!state.window) return;
    ensure_init();

    auto draft = std::make_shared<std::vector<bool>>(target_visible_cols);
    std::vector<ktui::WidgetPtr> checks;
    if (col_titles.size() > 1) {
        checks.reserve(col_titles.size() - 1);
    }
    for (size_t i = 1; i < col_titles.size() && i < draft->size(); ++i) {
        checks.push_back(
            ktui::Checkbox(col_titles[i])
                .checked((*draft)[i])
                .on_change([draft, i](bool on) {
                    (*draft)[i] = on;
                })
        );
    }

    ktui::WidgetPtr body = ktui::ScrollView {
        ktui::VStack(std::move(checks))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(8.0f)
    }.max_height(320.0f).reserve_scrollbar_space(true);

    ktui::ContentDialog(title)
        .content(description)
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .secondary_button(KTMT("Restore defaults"))
        .close_button(KTMT("Cancel"))
        .width(360.0f)
        .on_result([&state, draft, &target_visible_cols, &cols_rev, reset_defaults](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Primary) {
                target_visible_cols = *draft;
                if (!target_visible_cols.empty()) target_visible_cols[0] = true;
                ++cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            } else if (res == ktui::ContentDialogResult::Secondary) {
                reset_defaults();
                ++cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            }
        })
        .show();
}

void append_column_header_menu_actions(
    std::vector<ktui::MenuFlyoutItem>& items,
    std::function<void()> on_select,
    std::function<void()> on_restore) {
    items.push_back(ktui::MenuFlyoutItem(KTMT("Select columns..."))
        .svg(menu_icons::kColumns)
        .on_click(std::move(on_select)));
    items.push_back(ktui::MenuFlyoutItem(KTMT("Restore default columns"))
        .svg(menu_icons::kRestart)
        .on_click(std::move(on_restore)));
}

void append_proc_terminate_items(std::vector<ktui::MenuFlyoutItem>& items, uint32_t pid) {
    items.push_back(ktui::MenuFlyoutItem(KTMT("End task"))
        .svg(menu_icons::kEndTask)
        .on_click([pid]() {
            notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
        }));
    items.push_back(ktui::MenuFlyoutItem(KTMT("End process tree"))
        .svg(menu_icons::kProcessTree)
        .on_click([pid]() {
            notify_status(KTMT("End process tree"), ktm::ProcessController::terminate_process_tree(pid));
        }));
}

void append_proc_inspect_items(std::vector<ktui::MenuFlyoutItem>& items, UiAppState& state, uint32_t pid) {
    // A menu can outlive its source row. Capture the identity, never the row pointer.
    const auto* p = state.snapshot ? SnapshotQuery::find_process_by_pid(*state.snapshot, pid) : nullptr;
    if (pid && p && p->create_time_100ns) {
        items.push_back(ktui::MenuFlyoutItem(
                is_process_monitored(state, pid) ? KTMT("Open process monitor") : KTMT("Monitor process"))
            .svg(menu_icons::kChart)
            .on_click([&state, pid, created = p->create_time_100ns]() {
                start_monitoring_process(state, pid, created);
            }));
    }
    items.push_back(ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
        .svg(menu_icons::kInspector)
        .on_click([&state, pid]() { show_process_inspector_dialog(state, pid); }));
}

ktui::MenuFlyoutItem make_proc_efficiency_item(uint32_t pid, bool is_eff) {
    return ktui::MenuFlyoutItem(KTMT("Efficiency mode"))
        .is_checkable(true)
        .checked(is_eff)
        .on_click([pid, is_eff]() {
            notify_status(KTMT("Efficiency mode"), ktm::ProcessController::set_efficiency_mode(pid, !is_eff));
        });
}

ktui::MenuFlyoutItem make_proc_priority_cores_item(
    UiAppState& state, uint32_t pid, ktm::ProcessPriority cur_prio) {
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color text_secondary = theme.colors.text_secondary;

    auto prio_state = std::make_shared<ktui::State<int>>(static_cast<int>(cur_prio));
    auto prio_committed = std::make_shared<int>(static_cast<int>(cur_prio));

    const auto io_res = ktm::ProcessController::get_io_priority(pid);
    const int init_io = io_res.ok() ? static_cast<int>(io_res.value) : -1;
    auto io_state = std::make_shared<ktui::State<int>>(init_io);
    auto io_committed = std::make_shared<int>(init_io);

    const auto mem_res = ktm::ProcessController::get_memory_priority(pid);
    const int init_mem = mem_res.ok() ? static_cast<int>(mem_res.value) : -1;
    auto mem_state = std::make_shared<ktui::State<int>>(init_mem);
    auto mem_committed = std::make_shared<int>(init_mem);

    const auto aff_res = ktm::ProcessController::get_affinity(pid);
    const bool aff_ok = aff_res.ok() && aff_res.value.system_mask != 0;
    const uint64_t sys_mask = aff_ok ? aff_res.value.system_mask : 0ULL;
    auto aff_state = std::make_shared<ktui::State<uint64_t>>(aff_ok ? aff_res.value.process_mask : 0ULL);

    std::vector<uint8_t> is_p_core;
    if (state.snapshot) {
        is_p_core = state.snapshot->performance.cpu.logical_is_p_core;
    }

    const std::string tab_lbls[4] = {
        KTMT("Process"),
        "I/O",
        KTMT("Memory"),
        KTMT("CPU cores")
    };
    float pivot_w = 0.0f;
    for (int i = 0; i < 4; ++i) {
        const float item_w = std::max(32.0f, std::ceil(ktui::TextMeasure::measure_width(tab_lbls[i], 12.5f)) + 16.0f);
        pivot_w += item_w;
        if (i + 1 < 4) pivot_w += 2.0f;
    }
    pivot_w = std::clamp(std::ceil(pivot_w), 188.0f, 260.0f);

    auto panel = ktui::Pivot({
            ktui::PivotItem(tab_lbls[0]),
            ktui::PivotItem(tab_lbls[1]),
            ktui::PivotItem(tab_lbls[2]),
            ktui::PivotItem(tab_lbls[3])
        })
        .width(pivot_w)
        .header_height(28.0f)
        .font_size(12.5f)
        .item_spacing(2.0f)
        .show_divider(true)
        .scrollable(true)
        .content_builder([pid, text_secondary, prio_state, prio_committed,
                          io_state, io_committed, mem_state, mem_committed,
                          aff_ok, sys_mask, aff_state, is_p_core](int tab) -> ktui::WidgetPtr {
            if (tab == 0) {
                return ktui::Box {
                    ktui::RadioGroup({
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::Realtime), KTMT("Realtime")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::High), KTMT("High")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::AboveNormal), KTMT("Above normal")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::Normal), KTMT("Normal")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::BelowNormal), KTMT("Below normal")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessPriority::Idle), KTMT("Low"))
                    })
                    .font_size(12.5f)
                    .spacing(2.0f)
                    .bind_two_way(*prio_state)
                    .on_change([pid, prio_state, prio_committed](int v) {
                        if (v == *prio_committed) return;
                        auto st = ktm::ProcessController::set_priority(pid, static_cast<ktm::ProcessPriority>(v));
                        if (st.ok()) {
                            *prio_committed = v;
                        } else {
                            prio_state->set(*prio_committed);
                        }
                        notify_status(KTMT("Set priority"), st);
                    })
                }
                .padding(ktui::EdgeInsets(2.0f, 8.0f, 4.0f, 8.0f));
            }
            if (tab == 1) {
                return ktui::Box {
                    ktui::RadioGroup({
                        ktui::RadioOption(static_cast<int>(ktm::ProcessIoPriority::High), KTMT("High")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessIoPriority::Normal), KTMT("Normal")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessIoPriority::Low), KTMT("Low")),
                        ktui::RadioOption(static_cast<int>(ktm::ProcessIoPriority::VeryLow), KTMT("Very low"))
                    })
                    .font_size(12.5f)
                    .spacing(2.0f)
                    .bind_two_way(*io_state)
                    .on_change([pid, io_state, io_committed](int v) {
                        if (v == *io_committed) return;
                        auto st = ktm::ProcessController::set_io_priority(pid, static_cast<ktm::ProcessIoPriority>(v));
                        if (st.ok()) {
                            *io_committed = v;
                        } else {
                            io_state->set(*io_committed);
                        }
                        notify_status(KTMT("Set I/O priority"), st);
                    })
                }
                .padding(ktui::EdgeInsets(2.0f, 8.0f, 4.0f, 8.0f));
            }
            if (tab == 2) {
                auto mem_lbl = [](const char* k, uint32_t v) {
                    return std::string(KTMT(k)) + " (" + std::to_string(v) + ")";
                };
                return ktui::Box {
                    ktui::RadioGroup({
                        ktui::RadioOption(5, mem_lbl("Normal", 5u)),
                        ktui::RadioOption(4, mem_lbl("Below normal", 4u)),
                        ktui::RadioOption(3, mem_lbl("Medium", 3u)),
                        ktui::RadioOption(2, mem_lbl("Low", 2u)),
                        ktui::RadioOption(1, mem_lbl("Very low", 1u))
                    })
                    .font_size(12.5f)
                    .spacing(2.0f)
                    .bind_two_way(*mem_state)
                    .on_change([pid, mem_state, mem_committed](int v) {
                        if (v == *mem_committed) return;
                        auto st = ktm::ProcessController::set_memory_priority(pid, static_cast<uint32_t>(v));
                        if (st.ok()) {
                            *mem_committed = v;
                        } else {
                            mem_state->set(*mem_committed);
                        }
                        notify_status(KTMT("Set memory priority"), st);
                    })
                }
                .padding(ktui::EdgeInsets(2.0f, 8.0f, 4.0f, 8.0f));
            }

            // Tab 3: CPU cores (native Button presets + native ToggleButton 4-column grid)
            if (!aff_ok) {
                return ktui::Box {
                    ktui::Text(KTMT("Unable to access CPU affinity"))
                        .font_size(12.5f)
                        .color(text_secondary)
                }
                .padding(ktui::EdgeInsets(12.0f, 8.0f));
            }

            const bool hybrid_cpu = !is_p_core.empty();
            uint64_t p_mask = 0;
            uint64_t e_mask = 0;
            if (hybrid_cpu) {
                for (uint32_t cpu = 0; cpu < 64 && cpu < is_p_core.size(); ++cpu) {
                    if ((sys_mask & (1ULL << cpu)) == 0) continue;
                    if (is_p_core[cpu] != 0) p_mask |= (1ULL << cpu);
                    else e_mask |= (1ULL << cpu);
                }
            }

            auto syncing = std::make_shared<bool>(false);
            auto apply_mask = [pid, aff_state, syncing](uint64_t next_mask) {
                if (next_mask == 0) return;
                auto st = ktm::ProcessController::set_affinity(pid, next_mask);
                if (st.ok()) {
                    *syncing = true;
                    aff_state->set(next_mask);
                    *syncing = false;
                }
                notify_status(KTMT("Set affinity"), st);
            };

            std::vector<ktui::WidgetPtr> preset_btns;
            preset_btns.push_back(
                ktui::Button(KTMT("All"))
                    .variant(ktui::ButtonVariant::Subtle)
                    .size(ktui::ButtonSize::Compact)
                    .height(24.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .on_click([apply_mask, sys_mask]() { apply_mask(sys_mask); })
            );
            if (hybrid_cpu && p_mask != 0 && e_mask != 0) {
                preset_btns.push_back(
                    ktui::Button(KTMT("P-cores"))
                        .variant(ktui::ButtonVariant::Subtle)
                        .size(ktui::ButtonSize::Compact)
                        .height(24.0f)
                        .padding(ktui::EdgeInsets(0.0f, 8.0f))
                        .on_click([apply_mask, p_mask]() { apply_mask(p_mask); })
                );
                preset_btns.push_back(
                    ktui::Button(KTMT("E-cores"))
                        .variant(ktui::ButtonVariant::Subtle)
                        .size(ktui::ButtonSize::Compact)
                        .height(24.0f)
                        .padding(ktui::EdgeInsets(0.0f, 8.0f))
                        .on_click([apply_mask, e_mask]() { apply_mask(e_mask); })
                );
            }

            std::vector<ktui::WidgetPtr> grid_rows;
            std::vector<ktui::WidgetPtr> cur_row;
            for (uint32_t cpu = 0; cpu < 64; ++cpu) {
                if ((sys_mask & (1ULL << cpu)) == 0) continue;
                std::string lbl;
                if (hybrid_cpu && cpu < is_p_core.size()) {
                    lbl = (is_p_core[cpu] != 0 ? "P" : "E") + std::to_string(cpu);
                } else {
                    lbl = "C" + std::to_string(cpu);
                }
                const bool init_on = (aff_state->get() & (1ULL << cpu)) != 0;
                cur_row.push_back(
                    ktui::Expanded {
                        ktui::ToggleButton(std::move(lbl))
                            .checked(init_on)
                            .size(ktui::ButtonSize::Compact)
                            .height(22.0f)
                            .font_size(11.0f)
                            .corner_radius(4.0f)
                            .bind(*aff_state, [syncing, cpu](ktui::RenderButton& b, uint64_t m) {
                                const bool want = (m & (1ULL << cpu)) != 0;
                                if (b.checked() != want) {
                                    *syncing = true;
                                    b.set_checked(want);
                                    *syncing = false;
                                }
                            })
                            .on_change([aff_state, apply_mask, syncing, cpu](bool want_on) {
                                if (*syncing) return;
                                const uint64_t cur = aff_state->get();
                                const uint64_t next = want_on ? (cur | (1ULL << cpu)) : (cur & ~(1ULL << cpu));
                                if (next == 0) {
                                    // 至少保留一个核心，回滚视觉选中态
                                    *syncing = true;
                                    aff_state->set(cur);
                                    *syncing = false;
                                    return;
                                }
                                apply_mask(next);
                            })
                    }
                );
                if (cur_row.size() == 4) {
                    grid_rows.push_back(
                        ktui::HStack(std::move(cur_row))
                            .align_items(ktui::AlignItems::Center)
                            .spacing(4.0f));
                    cur_row.clear();
                }
            }
            if (!cur_row.empty()) {
                while (cur_row.size() < 4) {
                    cur_row.push_back(ktui::Expanded { ktui::Box().height(22.0f) });
                }
                grid_rows.push_back(
                    ktui::HStack(std::move(cur_row))
                        .align_items(ktui::AlignItems::Center)
                        .spacing(3.0f));
            }

            return ktui::Box {
                ktui::VStack {
                    ktui::HStack(std::move(preset_btns))
                        .align_items(ktui::AlignItems::Center)
                        .spacing(4.0f),
                    ktui::ScrollView {
                        ktui::VStack(std::move(grid_rows))
                            .align_items(ktui::AlignItems::Stretch)
                            .spacing(3.0f)
                    }
                    .max_height(136.0f)
                    .reserve_scrollbar_space(true)
                }
                .align_items(ktui::AlignItems::Stretch)
                .spacing(5.0f)
            }
            .padding(ktui::EdgeInsets(4.0f, 4.0f, 4.0f, 4.0f));
        });

    return ktui::MenuFlyoutItem(KTMT("Priority & cores"))
        .svg(menu_icons::kPriority)
        .sub_items({
            ktui::MenuFlyoutItem::widget(std::move(panel))
        });
}

ktui::MenuFlyoutItem make_proc_go_to_details_item(UiAppState& state, uint32_t pid) {
    return ktui::MenuFlyoutItem(KTMT("Go to details"))
        .svg(menu_icons::kGoTo)
        .disabled(pid == 0)
        .on_click([&state, pid]() {
            state.selected_detail_pid.set(pid);
            state.pending_select_detail_pid = pid;
            state.nav_selected.set("details");
        });
}

ktui::MenuFlyoutItem make_proc_open_location_item(const std::string& ppath) {
    return ktui::MenuFlyoutItem(KTMT("Open file location"))
        .svg(menu_icons::kFolderOpen)
        .disabled(ppath.empty())
        .on_click([ppath]() {
            notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(ppath));
        });
}

ktui::MenuFlyoutItem make_proc_copy_item(const ktm::ProcessInfo* proc, uint32_t pid) {
    const std::string name = proc ? proc->name : std::string{};
    const std::string pid_str = (pid > 0) ? std::to_string(pid) : std::string{};
    const std::string path = proc ? proc->image_path : std::string{};
    const std::string cmdline = proc ? proc->command_line : std::string{};
    const std::string user = proc ? proc->user_name : std::string{};

    auto make_copy_entry = [](const char* label, std::string value) {
        const bool empty = value.empty();
        std::string title(label);
        return ktui::MenuFlyoutItem(label)
            .disabled(empty)
            .on_click([value = std::move(value), title = std::move(title)]() {
                if (copy_text_to_clipboard(value)) {
                    ktui::Toast(KTMT("Copied to clipboard"))
                        .title(title)
                        .severity(ktui::ToastSeverity::Success)
                        .show();
                }
            });
    };

    return ktui::MenuFlyoutItem(KTMT("Copy"))
        .svg(menu_icons::kCopy)
        .sub_items({
            make_copy_entry(KTMT("Process name"), name),
            make_copy_entry("PID", pid_str),
            make_copy_entry(KTMT("File path"), path),
            make_copy_entry(KTMT("Command line"), cmdline),
            make_copy_entry(KTMT("User name"), user),
        });
}

ktui::MenuFlyoutItem make_proc_properties_item(const std::string& ppath) {
    return ktui::MenuFlyoutItem(KTMT("Properties"))
        .svg(menu_icons::kInfo)
        .disabled(ppath.empty())
        .on_click([ppath]() {
            notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(ppath));
        });
}

ktui::MenuFlyoutItem make_proc_dump_item(uint32_t pid, const std::string& pname, const char* dump_label) {
    return ktui::MenuFlyoutItem(dump_label)
        .svg(menu_icons::kDump)
        .on_click([pid, pname]() { show_create_dump_flow(pid, pname); });
}

} // namespace ktm::ui
