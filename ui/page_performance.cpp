#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/platform_hooks.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#include <cstdarg>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace ktm::ui {

namespace {

void chart_diag(const char* fmt, ...) {
#if defined(_WIN32)
    static FILE* fp = []() -> FILE* {
        if (!GetEnvironmentVariableA("KTM_CHART_DIAG", nullptr, 0)) return nullptr;
        char path[MAX_PATH];
        if (!GetTempPathA(MAX_PATH, path)) return nullptr;
        strcat_s(path, "ktm_chart_diag.log");
        FILE* f = nullptr;
        fopen_s(&f, path, "w");
        return f;
    }();
    if (!fp) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fflush(fp);
#else
    (void)fmt;
#endif
}
#define CHART_DIAG(...) chart_diag(__VA_ARGS__)

ktui::Color color_hex(uint32_t rgb, float a = 1.0f) noexcept {
    return ktui::Color{
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        a
    };
}


// 原生 GPU 波形渲染：1 序列 = 1 图元，面积填充 + 折线描边 + 虚线全部由 1D 高度纹理在着色器内逐像素求出。
// 每帧图元数从 ~700 胶囊 + ~140 矩形/序列降为每序列 1 个，彻底消除柱状阶梯与 GPU 高占用。
using VectorSeries = WaveformSeries;

// 每个图表画布的增量滚动状态：内容签名 + 上次绘制时的整数设备像素位移。
// 滚动相位每次推进 1 设备像素时，只需把绘图区像素整体平移 1px 并重绘竖向网格线/边缘瓦片，
// 其余瓦片全部跳过重算，避免整块图表区域每秒数十次全量光栅化。
struct ChartBlitTrack {
    uint64_t content_hash{0};
    int32_t painted_shift_px{0};
    int32_t requested_px{-1};
    float step_scale{0.0f}; // 每个采样间隔对应的设备像素数 (dx * render_scale)
    ktui::Rect rect_px{};
    bool valid{false};
};

std::unordered_map<std::string, ChartBlitTrack>& chart_tracks() {
    static std::unordered_map<std::string, ChartBlitTrack> tracks;
    return tracks;
}

inline uint64_t blit_hash_step(uint64_t h, uint64_t v) noexcept {
    h ^= v;
    h *= 0x100000001b3ULL;
    return h;
}

inline uint64_t blit_hash_f32(uint64_t h, float v) noexcept {
    uint32_t b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return blit_hash_step(h, b);
}

inline uint64_t blit_hash_rect(uint64_t h, const ktui::Rect& r) noexcept {
    h = blit_hash_f32(h, r.min_x);
    h = blit_hash_f32(h, r.min_y);
    h = blit_hash_f32(h, r.max_x);
    h = blit_hash_f32(h, r.max_y);
    return h;
}

} // namespace

static uint64_t chart_diag_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool chart_scroll_phase_changed(const char* blit_id, float phase) {
    if (!blit_id || !*blit_id) return false;
    auto& tracks = chart_tracks();
    auto it = tracks.find(blit_id);
    if (it == tracks.end() || it->second.step_scale <= 0.0f) return true;
    auto& tr = it->second;
    const int32_t want = static_cast<int32_t>(std::lround(std::clamp(phase, 0.0f, 1.0f) * tr.step_scale));
    if (tr.requested_px == want) return false;
    tr.requested_px = want;
    return true;
}

void chart_scroll_track_reset(const char* blit_id) {
    // 数据刷新 (state.rev) 时必须作废上一帧签名并强制全量重绘，
    // 否则 valid 残留会让增量搬移误用旧数据对应的 backbuffer 像素。
    CHART_DIAG("[%llu] RESET %s\n", (unsigned long long)chart_diag_ms(), blit_id ? blit_id : "(null)");
    chart_scroll_track_invalidate(blit_id);
}

void chart_scroll_track_invalidate(const char* blit_id) {
    if (!blit_id || !*blit_id) return;
    CHART_DIAG("[%llu] INVALIDATE %s\n", (unsigned long long)chart_diag_ms(), blit_id);
    chart_tracks().erase(blit_id);
}

void chart_scroll_tracks_clear() {
    CHART_DIAG("[%llu] CLEAR_ALL size=%zu\n", (unsigned long long)chart_diag_ms(), chart_tracks().size());
    chart_tracks().clear();
}

void draw_win11_waveform(
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const std::vector<WaveformSeries>& series_list,
    float max_val,
    uint32_t accent_rgb,
    bool is_dark,
    int grid_cols,
    int grid_rows,
    float stream_phase,
    const char* blit_id) {
    if (box.width() < 6.0f || box.height() < 6.0f) return;
    if (max_val <= 0.0001f) max_val = 100.0f;

    const ktui::Color bg = is_dark ? ktui::Color{0.085f, 0.09f, 0.10f, 0.90f}
                                   : ktui::Color{1.0f, 1.0f, 1.0f, 0.95f};
    const ktui::Color border_c = color_hex(accent_rgb, is_dark ? 0.65f : 0.75f);
    const ktui::Color grid_c = color_hex(accent_rgb, is_dark ? 0.14f : 0.12f);

    ctx.draw_rect(box, bg, 0.0f, 0.0f);

    const ktui::Rect plot = ktui::Rect::from_xywh(
        box.min_x + 1.0f, box.min_y + 1.0f,
        std::max(2.0f, box.width() - 2.0f),
        std::max(2.0f, box.height() - 2.0f));
    ctx.push_clip(plot, 0.0f);

    const float lead = std::clamp(stream_phase, 0.0f, 1.0f);
    const float usable_h = std::max(1.0f, plot.height() - 1.5f);
    const float rs = std::max(1.0f, ctx.render_scale());
    const float inv_rs = 1.0f / rs;
    constexpr float kDashLen = 5.0f;
    constexpr float kGapLen = 3.5f;
    constexpr float kDashPeriod = kDashLen + kGapLen;

    // 所有序列共享同一采样点数 (pad_history => 当前时间跨度窗口点数)；滚动位移按 1 设备像素量化，便于 GPU 整像素平移
    size_t n_common = 0;
    bool same_n = true;
    for (const auto& s : series_list) {
        if (s.vals.size() < 2) continue;
        if (n_common == 0) {
            n_common = s.vals.size();
        } else if (s.vals.size() != n_common) {
            same_n = false;
        }
    }
    float step_scale = 0.0f;
    int32_t shift_px = 0;
    if (n_common >= 2) {
        const float denom0 = (n_common >= 3) ? static_cast<float>(n_common - 2) : 1.0f;
        step_scale = (plot.width() / denom0) * rs;
        shift_px = static_cast<int32_t>(std::lround(lead * step_scale));
    }
    const float shift = static_cast<float>(shift_px) * inv_rs;

    ChartBlitTrack* track = nullptr;
    uint64_t content_hash = 0;
    ktui::Rect blit_rect_px{};
    if (blit_id && *blit_id) {
        auto& tracks = chart_tracks();
        if (tracks.size() > 256) tracks.clear();
        track = &tracks[blit_id];
        content_hash = 0xcbf29ce484222325ULL;
        content_hash = blit_hash_rect(content_hash, box);
        content_hash = blit_hash_f32(content_hash, max_val);
        content_hash = blit_hash_step(content_hash, accent_rgb);
        content_hash = blit_hash_step(content_hash, is_dark ? 1u : 0u);
        content_hash = blit_hash_step(content_hash,
            static_cast<uint64_t>(grid_cols) | (static_cast<uint64_t>(grid_rows) << 16));
        content_hash = blit_hash_step(content_hash, static_cast<uint64_t>(n_common));
        content_hash = blit_hash_step(content_hash, static_cast<uint64_t>(series_list.size()));
        for (const auto& s : series_list) {
            content_hash = blit_hash_step(content_hash, static_cast<uint64_t>(s.vals.size()));
            content_hash = blit_hash_step(content_hash, s.rgb);
            content_hash = blit_hash_f32(content_hash, s.stroke_w);
            content_hash = blit_hash_step(content_hash, (s.fill_area ? 1u : 0u) | (s.dashed ? 2u : 0u));
            const size_t vn = s.vals.size();
            if (vn <= 256) {
                for (float v : s.vals) content_hash = blit_hash_f32(content_hash, v);
            } else {
                const size_t step = vn / 128;
                for (size_t i = 0; i < vn; i += step) {
                    content_hash = blit_hash_f32(content_hash, s.vals[i]);
                }
                content_hash = blit_hash_f32(content_hash, s.vals[vn - 2]);
                content_hash = blit_hash_f32(content_hash, s.vals[vn - 1]);
            }
        }
        blit_rect_px = ctx.chart_blit_rect_px(plot);
        content_hash = blit_hash_rect(content_hash, blit_rect_px);

        const int32_t delta = shift_px - track->painted_shift_px;
        const bool big_enough = (blit_rect_px.max_x - blit_rect_px.min_x >= 160.0f) &&
                                (blit_rect_px.max_y - blit_rect_px.min_y >= 96.0f);
        const bool blit_hit = track->valid && same_n && big_enough &&
            track->content_hash == content_hash && (delta == 1 || delta == -1);
        CHART_DIAG("[%llu] DRAW %s valid=%d same_n=%d big=%d hasheq=%d delta=%d shift=%d painted=%d blit=%d\n",
            (unsigned long long)chart_diag_ms(), blit_id, track->valid ? 1 : 0, same_n ? 1 : 0,
            big_enough ? 1 : 0, track->content_hash == content_hash ? 1 : 0,
            delta, shift_px, track->painted_shift_px, blit_hit ? 1 : 0);
        if (blit_hit) {
            if (ctx.report_chart_scroll_blit(plot, delta)) {
                // 竖向网格线不随波形水平平移，其所在像素列必须重绘
                if (grid_cols > 1) {
                    const float col_w = plot.width() / static_cast<float>(grid_cols);
                    for (int c = 1; c < grid_cols; ++c) {
                        const float x = std::round(plot.min_x + static_cast<float>(c) * col_w) + 0.5f;
                        ctx.add_chart_scroll_blit_extra_dirty(
                            ktui::Rect{x - 2.5f, plot.min_y - 2.5f, x + 2.5f, plot.max_y + 2.5f});
                    }
                }
            }
        }
    }

    if (grid_rows > 1) {
        for (int r = 1; r < grid_rows; ++r) {
            const float y = std::round(plot.min_y + plot.height() * (static_cast<float>(r) / static_cast<float>(grid_rows))) + 0.5f;
            ctx.draw_line(ktui::PointF{plot.min_x, y}, ktui::PointF{plot.max_x, y}, grid_c, 1.0f);
        }
    }
    if (grid_cols > 1) {
        const float col_w = plot.width() / static_cast<float>(grid_cols);
        for (int c = 1; c < grid_cols; ++c) {
            const float x = std::round(plot.min_x + static_cast<float>(c) * col_w) + 0.5f;
            ctx.draw_line(ktui::PointF{x, plot.min_y}, ktui::PointF{x, plot.max_y}, grid_c, 1.0f);
        }
    }

    // 复用高度缓冲，避免每帧为每条序列分配内存；draw_waveform 会立即拷贝进 Renderer 的扁平高度数组
    static thread_local std::vector<float> heights;

    for (const auto& s : series_list) {
        const size_t n = s.vals.size();
        if (n < 2) continue;

        // 与原折线几何严格同源：n >= 3 时用 n - 2 作可视区间分母，左右各留 1 格缓冲
        const float denom = (n >= 3) ? static_cast<float>(n - 2) : 1.0f;
        const float dx_orig = plot.width() / denom;
        const float total_span = static_cast<float>(n - 1) * dx_orig;

        // 采样点 i 位于 (x0 + i*dx, y_base + h[i]*y_scale)，h[i] = clamp(vals[i]/max_val, 0, 1)
        const float x0 = plot.max_x - total_span + shift;
        const float y_base = plot.max_y - 0.5f;
        const float y_scale = -usable_h;

        // 长跨度点数远超画布像素宽时，执行保峰值 Min-Max 降采样，防止每帧绘制数万顶点
        const size_t max_draw_pts = std::max<size_t>(128, static_cast<size_t>(std::ceil(plot.width())) * 2);
        float dx = dx_orig;
        if (n > max_draw_pts && plot.width() >= 16.0f) {
            const size_t buckets = max_draw_pts / 2;
            heights.clear();
            heights.reserve(buckets * 2);
            for (size_t b = 0; b < buckets; ++b) {
                const size_t i_start = (b * n) / buckets;
                const size_t i_end = ((b + 1) * n) / buckets;
                float min_v = s.vals[i_start];
                float max_v = min_v;
                size_t min_i = i_start;
                size_t max_i = i_start;
                for (size_t i = i_start + 1; i < i_end; ++i) {
                    const float v = s.vals[i];
                    if (v < min_v) { min_v = v; min_i = i; }
                    if (v > max_v) { max_v = v; max_i = i; }
                }
                const float h_min = std::clamp(min_v / max_val, 0.0f, 1.0f);
                const float h_max = std::clamp(max_v / max_val, 0.0f, 1.0f);
                if (min_i <= max_i) {
                    heights.push_back(h_min);
                    heights.push_back(h_max);
                } else {
                    heights.push_back(h_max);
                    heights.push_back(h_min);
                }
            }
            dx = (heights.size() >= 2) ? (total_span / static_cast<float>(heights.size() - 1)) : dx_orig;
        } else {
            heights.resize(n);
            for (size_t i = 0; i < n; ++i) {
                heights[i] = std::clamp(s.vals[i] / max_val, 0.0f, 1.0f);
            }
        }

        const ktui::Color line_c = color_hex(s.rgb, 0.95f);
        // 描边与面积填充共用同一颜色，填充覆盖率再乘 fill_alpha
        const float fill_alpha = s.fill_area ? (is_dark ? 0.22f : 0.16f) : 0.0f;
        const float dash_period = s.dashed ? kDashPeriod : 0.0f;
        const float dash_duty = kDashLen / kDashPeriod;

        ctx.draw_waveform(plot, x0, dx, y_base, y_scale,
                          std::span<const float>(heights.data(), heights.size()),
                          line_c, s.stroke_w, fill_alpha, dash_period, dash_duty);
    }

    ctx.pop_clip();
    ctx.draw_rect(box, border_c, 0.0f, 1.0f);

    if (track) {
        track->content_hash = content_hash;
        track->painted_shift_px = shift_px;
        track->step_scale = step_scale;
        track->requested_px = shift_px;
        track->rect_px = blit_rect_px;
        track->valid = true;
    }
}

void clear_chart_inspect(UiAppState& state) {
    if (!state.chart_inspect.active) return;
    state.chart_inspect = ChartInspectState{};
    state.chart_inspect_rev.set(state.chart_inspect_rev.get() + 1);
}

void begin_or_update_chart_inspect(
    UiAppState& state,
    const std::string& chart_id,
    ktui::PointF local_pos,
    ktui::Vec2 sz,
    const std::function<void(ChartInspectState&)>& populate_fn,
    int sub_index,
    bool pinned) {
    const float plot_w = std::max(1.0f, sz.x - 2.0f);
    const float norm_x = std::clamp((local_pos.x - 1.0f) / plot_w, 0.0f, 1.0f);

    if (!state.chart_inspect.active || state.chart_inspect.chart_id != chart_id ||
        state.chart_inspect.sub_index != sub_index) {
        ChartInspectState next;
        next.active = true;
        next.pinned = pinned;
        next.chart_id = chart_id;
        sync_inspect_timing(state, next);
        next.sub_index = sub_index;
        next.frozen_phase = state.chart_scroll_phase.get();
        if (populate_fn) {
            populate_fn(next);
        }
        state.chart_inspect = std::move(next);
    } else if (pinned && !state.chart_inspect.pinned) {
        // 从悬停预览转成点击固定：以点击时刻的实时数据和滚动相位冻结
        state.chart_inspect.pinned = true;
        state.chart_inspect.frozen_phase = state.chart_scroll_phase.get();
        state.chart_inspect.frozen_series.clear();
        state.chart_inspect.max_val = 100.0f;
        sync_inspect_timing(state, state.chart_inspect);
        if (populate_fn) {
            populate_fn(state.chart_inspect);
        }
    } else if (pinned) {
        state.chart_inspect.pinned = true;
    }

    state.chart_inspect.norm_x = norm_x;
    state.chart_inspect_rev.set(state.chart_inspect_rev.get() + 1);
}

void draw_chart_inspect_overlay(
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const ChartInspectState& inspect,
    bool is_dark) {
    if (!inspect.active || inspect.frozen_series.empty()) return;
    if (box.width() < 20.0f || box.height() < 16.0f) return;

    const ktui::Rect plot = ktui::Rect::from_xywh(
        box.min_x + 1.0f, box.min_y + 1.0f,
        std::max(2.0f, box.width() - 2.0f),
        std::max(2.0f, box.height() - 2.0f));
    const float usable_h = std::max(1.0f, plot.height() - 1.5f);
    const float max_val = (inspect.max_val > 0.0001f) ? inspect.max_val : 100.0f;
    const float lead = std::clamp(inspect.frozen_phase, 0.0f, 1.0f);
    const float x = std::clamp(plot.min_x + inspect.norm_x * plot.width(), plot.min_x, plot.max_x);

    ctx.push_clip(plot, 0.0f);

    // 纵向定位线
    const ktui::Color line_col = is_dark
        ? ktui::Color{1.0f, 1.0f, 1.0f, 0.55f}
        : ktui::Color{0.10f, 0.12f, 0.18f, 0.50f};
    ctx.draw_line(ktui::PointF{x, plot.min_y}, ktui::PointF{x, plot.max_y}, line_col, 1.0f);

    // 计算每条曲线在 x 处的插值数值并绘制交点圆点
    struct RowEntry {
        uint32_t rgb;
        std::string text;
    };
    std::vector<RowEntry> rows;
    rows.reserve(inspect.frozen_series.size());

    for (const auto& s : inspect.frozen_series) {
        const size_t n = s.vals.size();
        if (n < 2) continue;
        const float denom = (n >= 3) ? static_cast<float>(n - 2) : 1.0f;
        const float dx = plot.width() / denom;
        const float inv_dx = (dx > 1e-4f) ? (1.0f / dx) : 0.0f;
        const float shift = lead * dx;
        const float fidx = static_cast<float>(n - 1) - (plot.max_x + shift - x) * inv_dx;

        float val = 0.0f;
        if (fidx <= 0.0f) {
            val = s.vals.front();
        } else if (fidx >= static_cast<float>(n - 1)) {
            val = s.vals.back();
        } else {
            const size_t i0 = static_cast<size_t>(fidx);
            const float frac = fidx - static_cast<float>(i0);
            val = s.vals[i0] + (s.vals[i0 + 1] - s.vals[i0]) * frac;
        }
        val = std::max(0.0f, val);

        const float norm_y = std::clamp(val / max_val, 0.0f, 1.0f);
        const float py = plot.max_y - norm_y * usable_h - 0.5f;

        // 交点小圆点
        const ktui::Color dot_ring = is_dark ? ktui::Color{0.10f, 0.11f, 0.13f, 0.95f}
                                             : ktui::Color{1.0f, 1.0f, 1.0f, 0.95f};
        ctx.draw_rect(ktui::Rect::from_xywh(x - 4.0f, py - 4.0f, 8.0f, 8.0f), dot_ring, 4.0f, 0.0f);
        ctx.draw_rect(ktui::Rect::from_xywh(x - 2.5f, py - 2.5f, 5.0f, 5.0f), color_hex(s.rgb, 1.0f), 2.5f, 0.0f);

        std::string vstr = s.format_value ? s.format_value(val) : std::to_string(static_cast<int>(std::lround(val)));
        rows.push_back(RowEntry{s.rgb, s.label.empty() ? vstr : (s.label + ": " + vstr)});
    }

    // 悬浮层文字与尺寸计算
    const int sec_ago = chart_seconds_at(inspect, inspect.norm_x);
    std::string header = format_duration_ago(sec_ago);
    if (inspect.data_paused) {
        header += std::string(" · ") + KTMT("Paused");
    }

    constexpr float kFontHdr = 10.5f;
    constexpr float kFontRow = 11.5f;
    constexpr float kPadX = 8.0f;
    constexpr float kPadY = 6.0f;
    constexpr float kRowH = 16.0f;
    constexpr float kSwatchW = 7.0f;
    constexpr float kSwatchGap = 6.0f;

    float max_w = ktui::TextMeasure::measure(header, kFontHdr).x;
    for (const auto& r : rows) {
        const float rw = kSwatchW + kSwatchGap + ktui::TextMeasure::measure(r.text, kFontRow).x;
        if (rw > max_w) max_w = rw;
    }

    const float tip_w = std::min(plot.width() - 8.0f, max_w + kPadX * 2.0f);
    const float tip_h = kPadY * 2.0f + 15.0f + static_cast<float>(rows.size()) * kRowH;

    if (tip_w >= 28.0f && tip_h >= 20.0f && plot.width() >= 40.0f && plot.height() >= 28.0f) {
        float tx = x + 10.0f;
        if (tx + tip_w > plot.max_x - 4.0f) {
            tx = x - tip_w - 10.0f;
        }
        tx = std::clamp(tx, plot.min_x + 4.0f, std::max(plot.min_x + 4.0f, plot.max_x - tip_w - 4.0f));
        float ty = plot.min_y + 6.0f;
        ty = std::clamp(ty, plot.min_y + 3.0f, std::max(plot.min_y + 3.0f, plot.max_y - tip_h - 3.0f));

        const ktui::Rect tip_rect = ktui::Rect::from_xywh(tx, ty, tip_w, tip_h);
        const ktui::Color tip_bg = is_dark
            ? ktui::Color{0.13f, 0.14f, 0.16f, 0.94f}
            : ktui::Color{0.99f, 0.99f, 1.00f, 0.96f};
        const ktui::Color tip_border = is_dark
            ? ktui::Color{1.0f, 1.0f, 1.0f, 0.18f}
            : ktui::Color{0.0f, 0.0f, 0.0f, 0.16f};
        const ktui::Color hdr_col = is_dark
            ? ktui::Color{0.68f, 0.72f, 0.78f, 1.0f}
            : ktui::Color{0.40f, 0.43f, 0.48f, 1.0f};
        const ktui::Color txt_col = is_dark
            ? ktui::Color{0.95f, 0.96f, 0.98f, 1.0f}
            : ktui::Color{0.10f, 0.11f, 0.14f, 1.0f};

        ctx.draw_rect(tip_rect, tip_bg, 5.0f, 0.0f);
        ctx.draw_rect(tip_rect, tip_border, 5.0f, 1.0f);

        float cy = ty + kPadY;
        ctx.draw_text(header, ktui::PointF{tx + kPadX, cy}, kFontHdr, hdr_col);
        cy += 15.0f;

        for (const auto& r : rows) {
            ctx.draw_rect(
                ktui::Rect::from_xywh(tx + kPadX, cy + 4.0f, kSwatchW, kSwatchW),
                color_hex(r.rgb, 1.0f), 2.0f, 0.0f);
            ctx.draw_text(r.text, ktui::PointF{tx + kPadX + kSwatchW + kSwatchGap, cy},
                          kFontRow, txt_col, ktui::FontWeight::Regular, false, "", true);
            cy += kRowH;
        }
    }

    ctx.pop_clip();
}

void sync_inspect_timing(const UiAppState& state, ChartInspectState& inspect) {
    const int speed_idx = state.update_speed_idx.get();
    const int effective_speed = (speed_idx == 3) ? state.prev_non_paused_speed_idx : speed_idx;
    inspect.data_paused = (speed_idx == 3);
    if (state.snapshot) inspect.sample_times_ms = state.snapshot->sample_times_ms;
    else inspect.sample_times_ms.clear();
    inspect.sample_interval_sec = (effective_speed == 0) ? 0.5f : ((effective_speed == 2) ? 2.0f : 1.0f);
}

int chart_seconds_ago_from(const ktm::SampleTimes& times, float sample_interval_sec, int samples_ago) {
    // Values are right-aligned in the current chart window. Only the blank leading
    // slots have no timestamps and need the nominal sampling interval.
    const int measured = std::min(samples_ago, std::max(0, static_cast<int>(times.size()) - 1));
    double seconds = (samples_ago - measured) * sample_interval_sec;
    if (measured > 0) {
        const auto then = times[times.size() - 1 - measured];
        if (times.latest() >= then) seconds += (times.latest() - then) / 1000.0;
    }
    return static_cast<int>(std::lround(seconds));
}

int chart_seconds_at_params(const ktm::SampleTimes& times, float sample_interval_sec,
                            int n, float frozen_phase, float norm_x) {
    if (n < 2) n = 60;
    const float phase = std::clamp(frozen_phase, 0.0f, 1.0f);
    const float pos = (n - 1) - ((1.0f - std::clamp(norm_x, 0.0f, 1.0f)) * std::max(1, n - 2) + phase);
    const int index = std::clamp(static_cast<int>(std::lround(pos)), 0, n - 1);
    return chart_seconds_ago_from(times, sample_interval_sec, n - 1 - index);
}

int chart_seconds_ago(const ChartInspectState& inspect, int samples_ago) {
    return chart_seconds_ago_from(inspect.sample_times_ms, inspect.sample_interval_sec, samples_ago);
}

int chart_seconds_at(const ChartInspectState& inspect, float norm_x) {
    // Match the waveform's horizontal transform, including the scrolling point
    // just beyond the right edge. Timestamps are relative to the latest sample.
    const int n = inspect.frozen_series.empty() || inspect.frozen_series.front().vals.empty()
        ? 60 : static_cast<int>(inspect.frozen_series.front().vals.size());
    return chart_seconds_at_params(inspect.sample_times_ms, inspect.sample_interval_sec,
                                   n, inspect.frozen_phase, norm_x);
}

ktui::WidgetPtr make_time_axis_row(UiAppState& state, std::string chart_id,
                                   std::shared_ptr<MonitoredProcessState> monitor) {
    const auto muted = ktui::ThemeContext::current().colors.text_secondary;
    auto endpoint = [&state, chart_id, monitor, muted](bool left) {
        auto label = [&state, chart_id, monitor, left]() {
            const auto& frozen = state.chart_inspect;
            const bool pinned = frozen.active && frozen.pinned &&
                (monitor ? frozen.chart_id == chart_id + ":" + std::to_string(monitor->active_tab.get())
                         : frozen.chart_id == chart_id);
            int seconds = 0;
            if (pinned) {
                seconds = chart_seconds_at(frozen, left ? 0.0f : 1.0f);
            } else {
                const int speed_idx = state.update_speed_idx.get();
                const int effective_speed = (speed_idx == 3) ? state.prev_non_paused_speed_idx : speed_idx;
                const float interval_sec = (effective_speed == 0) ? 0.5f : ((effective_speed == 2) ? 2.0f : 1.0f);
                static const ktm::SampleTimes kEmptyTimes;
                const ktm::SampleTimes& times = monitor
                    ? monitor->sample_times_ms
                    : (state.snapshot ? state.snapshot->sample_times_ms : kEmptyTimes);
                const int window_points = static_cast<int>(
                    monitor ? monitor_history_window_points(state) : history_window_points(state));
                seconds = chart_seconds_at_params(times, interval_sec, window_points,
                                                  state.chart_scroll_phase.get(), left ? 0.0f : 1.0f);
            }
            if (!left) return std::to_string(seconds);
            return format_duration_short(seconds);
        };
        auto refresh = [label](ktui::RenderText& t, uint64_t) { t.set_text(label()); };
        return ktui::Text(label()).font_size(11.0f).color(muted).tabular_nums(true)
            .bind(state.rev, refresh)
            .bind(state.chart_inspect_rev, refresh)
            .bind(state.update_speed_idx, [label](ktui::RenderText& t, int) { t.set_text(label()); })
            .bind(state.chart_scroll_phase, [label, shifted = std::make_shared<bool>(state.chart_scroll_phase.get() > 0.5f)]
                  (ktui::RenderText& t, float phase) {
                // Only crossing half a sample changes the rounded endpoint index.
                if (*shifted == (phase > 0.5f)) return;
                *shifted = phase > 0.5f;
                t.set_text(label());
            });
    };
    return ktui::HStack {
        endpoint(true), ktui::Spacer(), endpoint(false)
    }.align_items(ktui::AlignItems::Center);
}

namespace {

ktui::MenuFlyoutItem make_update_speed_submenu(UiAppState& state) {
    const int sp = state.update_speed_idx.get();
    return ktui::MenuFlyoutItem(KTMT("Update speed"))
        .svg(menu_icons::kSpeed)
        .sub_items({
            ktui::MenuFlyoutItem(KTMT("High")).radio(true).checked(sp == 0).on_click([&state]() { apply_update_speed(state, 0); }),
            ktui::MenuFlyoutItem(KTMT("Normal")).radio(true).checked(sp == 1).on_click([&state]() { apply_update_speed(state, 1); }),
            ktui::MenuFlyoutItem(KTMT("Low")).radio(true).checked(sp == 2).on_click([&state]() { apply_update_speed(state, 2); }),
            ktui::MenuFlyoutItem(KTMT("Paused")).radio(true).checked(sp == 3).on_click([&state]() { apply_update_speed(state, 3); })
        });
}

std::vector<float> pad_history(const ktm::PerfHistory& rb, size_t window) {
    if (window == 0) return {};
    std::vector<float> out(window, 0.0f);
    const size_t sz = rb.size();
    const size_t take = (window < sz) ? window : sz;
    const size_t src_off = sz - take;
    const size_t dst_off = window - take;
    for (size_t i = 0; i < take; ++i) {
        float v = rb[src_off + i];
        if (!std::isfinite(v) || v < 0.0f) v = 0.0f;
        else if (v > 1e9f) v = 1e9f;
        out[dst_off + i] = v;
    }
    return out;
}

inline size_t sidebar_history_window_points(const UiAppState& state) {
    return std::min<size_t>(history_window_points(state), 60);
}

std::string single_chart_top_left(const UiAppState& state) {
    const std::string sel = state.perf_selected.get();
    if (sel == "cpu") return KTMT("% utilization");
    if (sel == "battery") return KTMT("Battery level");
    if (sel.rfind("net:", 0) == 0) return KTMT("Throughput");
    return KTMT("% utilization");
}

std::string single_chart_top_right(const UiAppState& state) {
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("net:", 0) == 0 && state.snapshot) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        const auto& nets = state.snapshot->performance.networks;
        if (idx < nets.size()) {
            float peak = 100.0f;
            for (float v : pad_history(nets[idx].recv_kbps_history, history_window_points(state))) if (v > peak) peak = v;
            for (float v : pad_history(nets[idx].send_kbps_history, history_window_points(state))) if (v > peak) peak = v;
            const float hi = peak * 1.15f;
            char b[48]{};
            if (hi >= 1000.0f) {
                std::snprintf(b, sizeof(b), "%.1f Mbps", hi / 1000.0f);
            } else {
                std::snprintf(b, sizeof(b), "%.0f Kbps", hi);
            }
            return b;
        }
    }
    return "100%";
}

std::string disk_transfer_top_right(const UiAppState& state) {
    if (!state.snapshot) return "100 KB/s";
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("disk:", 0) != 0) return "100 KB/s";
    size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
    const auto& disks = state.snapshot->performance.disks;
    if (idx >= disks.size()) return "100 KB/s";
    float peak_kbps = 100.0f;
    for (float v : pad_history(disks[idx].read_kbps_history, history_window_points(state))) if (v > peak_kbps) peak_kbps = v;
    for (float v : pad_history(disks[idx].write_kbps_history, history_window_points(state))) if (v > peak_kbps) peak_kbps = v;
    const float hi = peak_kbps * 1.15f;
    char b[48]{};
    if (hi >= 1024.0f) {
        std::snprintf(b, sizeof(b), "%.1f MB/s", hi / 1024.0f);
    } else {
        std::snprintf(b, sizeof(b), "%.0f KB/s", hi);
    }
    return b;
}

bool is_gpu_or_npu_sel(const std::string& sel) {
    return sel.rfind("gpu:", 0) == 0 || sel.rfind("npu:", 0) == 0;
}

const ktm::GpuPerformance* current_gpu(const UiAppState& state) {
    if (!state.snapshot) return nullptr;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("gpu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        const auto& gpus = state.snapshot->performance.gpus;
        return (idx < gpus.size()) ? &gpus[idx] : nullptr;
    }
    if (sel.rfind("npu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        const auto& npus = state.snapshot->performance.npus;
        return (idx < npus.size()) ? &npus[idx] : nullptr;
    }
    return nullptr;
}

std::string format_disk_title(const ktm::DiskPerformance& d) {
    std::string s = std::string(KTMT("Disk")) + " " + std::to_string(d.index);
    if (!d.drive_letters.empty()) {
        s += " (" + d.drive_letters + ")";
    }
    return s;
}

std::string build_perf_header_title(const UiAppState& state) {
    if (!state.snapshot) return "CPU";
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();
    if (sel == "cpu") return "CPU";
    if (sel == "mem") return KTMT("Memory");
    if (sel == "battery") return KTMT("Battery");
    if (sel == "bluetooth") return KTMT("Bluetooth");
    if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        if (idx < perf.disks.size()) return format_disk_title(perf.disks[idx]);
    }
    if (sel.rfind("net:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) return perf.networks[idx].name;
    }
    if (sel.rfind("gpu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.gpus.size()) return "GPU " + std::to_string(perf.gpus[idx].index);
    }
    if (sel.rfind("npu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.npus.size()) return "NPU " + std::to_string(perf.npus[idx].index);
    }
    return KTMT("Performance");
}

std::string build_perf_header_model(const UiAppState& state) {
    if (!state.snapshot) return "";
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();
    if (sel == "cpu") return perf.cpu.name;
    if (sel == "mem") return fmt_bytes(perf.memory.total_physical_bytes);
    if (sel == "battery") {
        if (!perf.battery.present) return KTMT("No battery");
        return perf.battery.is_charging ? KTMT("Charging") : (perf.battery.ac_online ? KTMT("Plugged in") : KTMT("On battery"));
    }
    if (sel == "bluetooth") {
        if (!perf.bluetooth.present) return KTMT("Not available");
        return perf.bluetooth.radio_name.empty() ? perf.bluetooth.manufacturer : perf.bluetooth.radio_name;
    }
    if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        if (idx < perf.disks.size()) return perf.disks[idx].model;
    }
    if (sel.rfind("net:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) return perf.networks[idx].description;
    }
    if (sel.rfind("gpu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.gpus.size()) return perf.gpus[idx].name;
    }
    if (sel.rfind("npu:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.npus.size()) return perf.npus[idx].name;
    }
    return "";
}

void paint_frozen_or_live(
    const UiAppState& state,
    const std::string& chart_id,
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const std::vector<VectorSeries>& live_series,
    float live_max_val,
    uint32_t live_accent,
    int grid_cols,
    int grid_rows,
    int sub_index = -1,
    const std::function<void(ChartInspectState&)>& inspect_fn = nullptr) {
    const bool is_dark = ktui::ThemeContext::current().is_dark;
    const bool inspect_match = state.chart_inspect.active &&
                               state.chart_inspect.chart_id == chart_id &&
                               state.chart_inspect.sub_index == sub_index;

    if (inspect_match && state.chart_inspect.pinned) {
        chart_scroll_track_invalidate(chart_id.c_str());
        std::vector<WaveformSeries> frozen;
        frozen.reserve(state.chart_inspect.frozen_series.size());
        for (const auto& fs : state.chart_inspect.frozen_series) {
            frozen.push_back(WaveformSeries{fs.vals, fs.rgb, fs.stroke_w, fs.fill_area, fs.dashed});
        }
        draw_win11_waveform(ctx, box, frozen, state.chart_inspect.max_val,
                            state.chart_inspect.accent_rgb, is_dark,
                            grid_cols, grid_rows, state.chart_inspect.frozen_phase);
        draw_chart_inspect_overlay(ctx, box, state.chart_inspect, is_dark);
        return;
    }

    if (inspect_match && inspect_fn) {
        ChartInspectState preview = state.chart_inspect;
        preview.pinned = false;
        preview.frozen_phase = state.chart_scroll_phase.get();
        preview.frozen_series.clear();
        preview.max_val = 100.0f;
        sync_inspect_timing(state, preview);
        inspect_fn(preview);
        // 悬停提示叠在同一画布上：禁用整像素平移搬移，否则旧提示像素会随波形一起被平移（拖影）
        chart_scroll_track_invalidate(chart_id.c_str());
        draw_win11_waveform(ctx, box, live_series, live_max_val, live_accent, is_dark,
                            grid_cols, grid_rows, state.chart_scroll_phase.get());
        draw_chart_inspect_overlay(ctx, box, preview, is_dark);
        return;
    }

    draw_win11_waveform(ctx, box, live_series, live_max_val, live_accent, is_dark,
                        grid_cols, grid_rows, state.chart_scroll_phase.get(), chart_id.c_str());
}

std::function<std::string(float)> fmt_pct_fn() {
    return [](float v) { return fmt_percent(static_cast<double>(v)); };
}

std::function<std::string(float)> fmt_kbps_fn() {
    return [](float kbps) { return fmt_rate_mb(static_cast<double>(kbps) * 1024.0); };
}

void populate_single_inspect(const UiAppState& state, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorCpu);
    out.grid_cols = 10;
    out.grid_rows = 10;
    if (!state.snapshot) return;
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();
    if (sel == "cpu") {
        out.accent_rgb = perf_metric_color(kPerfColorCpu);
        out.frozen_series.push_back({KTMT("Utilization"), pad_history(perf.cpu.total_history, history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.5f, true, false, fmt_pct_fn()});
        if (state.cpu_show_kernel_times.get()) {
            out.frozen_series.push_back({KTMT("Kernel times"), pad_history(perf.cpu.kernel_history, history_window_points(state)), 0xD83B01, 1.25f, true, true, fmt_pct_fn()});
        }
    } else if (sel == "battery") {
        out.accent_rgb = perf_metric_color(kPerfColorBattery);
        out.frozen_series.push_back({KTMT("Battery"), pad_history(perf.battery.charge_history, history_window_points(state)), perf_metric_color(kPerfColorBattery), 1.5f, true, false, fmt_pct_fn()});
    } else if (sel.rfind("net:", 0) == 0) {
        out.accent_rgb = perf_metric_color(kPerfColorNet);
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) {
            auto recv = pad_history(perf.networks[idx].recv_kbps_history, history_window_points(state));
            auto send = pad_history(perf.networks[idx].send_kbps_history, history_window_points(state));
            float peak = 100.0f;
            for (float v : recv) if (v > peak) peak = v;
            for (float v : send) if (v > peak) peak = v;
            out.max_val = peak * 1.15f;
            auto net_fmt = [](float kbps) { return fmt_net_mbps(static_cast<double>(kbps) * 1024.0 * 8.0); };
            out.frozen_series.push_back({KTMT("Receive"), std::move(recv), perf_metric_color(kPerfColorNet), 1.5f, true, false, net_fmt});
            out.frozen_series.push_back({KTMT("Send"), std::move(send), 0xE89B3C, 1.3f, false, true, net_fmt});
        }
    }
}

void populate_mem_inspect(const UiAppState& state, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorMem);
    out.grid_cols = 10;
    out.grid_rows = 10;
    if (!state.snapshot) return;
    const auto& mem = state.snapshot->performance.memory;
    const uint64_t total_b = mem.total_physical_bytes;
    out.frozen_series.push_back({
        KTMT("In use"),
        pad_history(mem.history, history_window_points(state)),
        perf_metric_color(kPerfColorMem), 1.5f, true, false,
        [total_b](float pct) {
            if (total_b > 0) {
                const uint64_t used = static_cast<uint64_t>(static_cast<double>(total_b) * (static_cast<double>(pct) / 100.0));
                return fmt_bytes(used) + " (" + fmt_percent(pct, 0) + ")";
            }
            return fmt_percent(pct);
        }
    });
}

void populate_disk_active_inspect(const UiAppState& state, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorDisk);
    out.grid_cols = 10;
    out.grid_rows = 6;
    if (!state.snapshot) return;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        const auto& disks = state.snapshot->performance.disks;
        if (idx < disks.size()) {
            out.frozen_series.push_back({KTMT("Active time"), pad_history(disks[idx].active_history, history_window_points(state)), perf_metric_color(kPerfColorDisk), 1.4f, true, false, fmt_pct_fn()});
        }
    }
}

void populate_disk_xfer_inspect(const UiAppState& state, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorDisk);
    out.grid_cols = 10;
    out.grid_rows = 4;
    if (!state.snapshot) return;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        const auto& disks = state.snapshot->performance.disks;
        if (idx < disks.size()) {
            auto rd = pad_history(disks[idx].read_kbps_history, history_window_points(state));
            auto wr = pad_history(disks[idx].write_kbps_history, history_window_points(state));
            float peak = 100.0f;
            for (float v : rd) if (v > peak) peak = v;
            for (float v : wr) if (v > peak) peak = v;
            out.max_val = peak * 1.15f;
            out.frozen_series.push_back({KTMT("Read"), std::move(rd), perf_metric_color(kPerfColorDisk), 1.25f, true, false, fmt_kbps_fn()});
            out.frozen_series.push_back({KTMT("Write"), std::move(wr), 0x9BC53D, 1.25f, false, true, fmt_kbps_fn()});
        }
    }
}

// Single-chart painter for CPU overall, Network, Battery
void paint_single_chart(const UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    const ktui::Rect box = ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y);

    std::vector<VectorSeries> series;
    float max_val = 100.0f;
    uint32_t accent = perf_metric_color(kPerfColorCpu);

    if (state.snapshot) {
        const auto& perf = state.snapshot->performance;
        const std::string sel = state.perf_selected.get();
        if (sel == "cpu") {
            accent = perf_metric_color(kPerfColorCpu);
            series.push_back({pad_history(perf.cpu.total_history, history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.5f, true, false});
            if (state.cpu_show_kernel_times.get()) {
                series.push_back({pad_history(perf.cpu.kernel_history, history_window_points(state)), 0xD83B01, 1.25f, true, true});
            }
        } else if (sel == "battery") {
            accent = perf_metric_color(kPerfColorBattery);
            series.push_back({pad_history(perf.battery.charge_history, history_window_points(state)), perf_metric_color(kPerfColorBattery), 1.5f, true, false});
        } else if (sel.rfind("net:", 0) == 0) {
            accent = perf_metric_color(kPerfColorNet);
            size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
            if (idx < perf.networks.size()) {
                auto recv = pad_history(perf.networks[idx].recv_kbps_history, history_window_points(state));
                auto send = pad_history(perf.networks[idx].send_kbps_history, history_window_points(state));
                float peak = 100.0f;
                for (float v : recv) if (v > peak) peak = v;
                for (float v : send) if (v > peak) peak = v;
                max_val = peak * 1.15f;
                series.push_back({std::move(recv), perf_metric_color(kPerfColorNet), 1.5f, true, false});
                series.push_back({std::move(send), 0xE89B3C, 1.3f, false, true});
            }
        }
    }
    if (series.empty()) {
        series.push_back({std::vector<float>(history_window_points(state), 0.0f), accent, 1.5f, true, false});
    }
    paint_frozen_or_live(state, "perf:single", ctx, box, series, max_val, accent, 10, 10, -1,
                         [&state](ChartInspectState& out) { populate_single_inspect(state, out); });
}

void paint_mem_chart(const UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    std::vector<VectorSeries> series;
    if (state.snapshot) {
        series.push_back({pad_history(state.snapshot->performance.memory.history, history_window_points(state)), perf_metric_color(kPerfColorMem), 1.5f, true, false});
    } else {
        series.push_back({std::vector<float>(history_window_points(state), 0.0f), perf_metric_color(kPerfColorMem), 1.5f, true, false});
    }
    paint_frozen_or_live(state, "perf:mem", ctx, ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, 100.0f, perf_metric_color(kPerfColorMem), 10, 10, -1,
                         [&state](ChartInspectState& out) { populate_mem_inspect(state, out); });
}

void paint_disk_active_chart(const UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    std::vector<VectorSeries> series;
    if (state.snapshot) {
        const std::string sel = state.perf_selected.get();
        if (sel.rfind("disk:", 0) == 0) {
            size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
            const auto& disks = state.snapshot->performance.disks;
            if (idx < disks.size()) {
                series.push_back({pad_history(disks[idx].active_history, history_window_points(state)), perf_metric_color(kPerfColorDisk), 1.4f, true, false});
            }
        }
    }
    if (series.empty()) series.push_back({std::vector<float>(history_window_points(state), 0.0f), perf_metric_color(kPerfColorDisk), 1.4f, true, false});
    paint_frozen_or_live(state, "perf:disk_active", ctx, ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, 100.0f, perf_metric_color(kPerfColorDisk), 10, 6, -1,
                         [&state](ChartInspectState& out) { populate_disk_active_inspect(state, out); });
}

void paint_disk_transfer_chart(const UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    std::vector<VectorSeries> series;
    float max_val = 100.0f;
    if (state.snapshot) {
        const std::string sel = state.perf_selected.get();
        if (sel.rfind("disk:", 0) == 0) {
            size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
            const auto& disks = state.snapshot->performance.disks;
            if (idx < disks.size()) {
                auto rd = pad_history(disks[idx].read_kbps_history, history_window_points(state));
                auto wr = pad_history(disks[idx].write_kbps_history, history_window_points(state));
                float peak_kbps = 100.0f;
                for (float v : rd) if (v > peak_kbps) peak_kbps = v;
                for (float v : wr) if (v > peak_kbps) peak_kbps = v;
                max_val = peak_kbps * 1.15f;
                series.push_back({std::move(rd), perf_metric_color(kPerfColorDisk), 1.25f, true, false});
                series.push_back({std::move(wr), 0x9BC53D, 1.25f, false, true});
            }
        }
    }
    if (series.empty()) series.push_back({std::vector<float>(history_window_points(state), 0.0f), perf_metric_color(kPerfColorDisk), 1.25f, true, false});
    paint_frozen_or_live(state, "perf:disk_xfer", ctx, ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, max_val, perf_metric_color(kPerfColorDisk), 10, 4, -1,
                         [&state](ChartInspectState& out) { populate_disk_xfer_inspect(state, out); });
}

// Resolve which engine a given GPU slot (0..7) displays
const ktm::GpuEngineUsage* resolve_gpu_slot_engine(const UiAppState& state, const ktm::GpuPerformance& g, size_t slot) {
    if (slot < state.gpu_slot_engines.size() && !state.gpu_slot_engines[slot].empty()) {
        const std::string& wanted = state.gpu_slot_engines[slot];
        for (const auto& e : g.engines) {
            if (e.name == wanted) return &e;
        }
    }
    if (slot < g.engines.size()) return &g.engines[slot];
    return nullptr;
}

void populate_gpu_slot_inspect(const UiAppState& state, size_t slot, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorGpu);
    out.grid_cols = 6;
    out.grid_rows = 5;
    std::string label = "GPU";
    std::vector<float> vals(history_window_points(state), 0.0f);
    if (const auto* g = current_gpu(state)) {
        if (const auto* eng = resolve_gpu_slot_engine(state, *g, slot)) {
            label = eng->name;
            vals = pad_history(eng->history, history_window_points(state));
        } else if (slot == 0) {
            vals = pad_history(g->overall_history, history_window_points(state));
        }
    }
    out.frozen_series.push_back({label, std::move(vals), perf_metric_color(kPerfColorGpu), 1.15f, true, false, fmt_pct_fn()});
}

void populate_gpu_focus_inspect(const UiAppState& state, ChartInspectState& out) {
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorGpu);
    out.grid_cols = 10;
    out.grid_rows = 10;
    std::string label = state.gpu_focus_engine.get();
    std::vector<float> vals(history_window_points(state), 0.0f);
    if (const auto* g = current_gpu(state)) {
        const ktm::GpuEngineUsage* found = nullptr;
        for (const auto& e : g->engines) {
            if (e.name == label) { found = &e; break; }
        }
        if (!found && !g->engines.empty()) {
            found = &g->engines[0];
            label = found->name;
        }
        vals = found ? pad_history(found->history, history_window_points(state)) : pad_history(g->overall_history, history_window_points(state));
    }
    out.frozen_series.push_back({label, std::move(vals), perf_metric_color(kPerfColorGpu), 1.5f, true, false, fmt_pct_fn()});
}

void populate_gpu_mem_inspect(const UiAppState& state, bool dedicated, ChartInspectState& out) {
    const uint32_t col = dedicated ? perf_metric_color(kPerfColorGpu) : perf_metric_color(kPerfColorCpu);
    out.max_val = 100.0f;
    out.accent_rgb = col;
    out.grid_cols = 10;
    out.grid_rows = 3;
    std::vector<float> vals(history_window_points(state), 0.0f);
    uint64_t cap = 0;
    if (const auto* g = current_gpu(state)) {
        vals = pad_history(dedicated ? g->dedicated_mem_history : g->shared_mem_history, history_window_points(state));
        cap = dedicated ? g->dedicated_total_bytes : g->shared_total_bytes;
    }
    out.frozen_series.push_back({
        dedicated ? KTMT("Dedicated GPU memory") : KTMT("Shared GPU memory"),
        std::move(vals), col, 1.15f, true, false,
        [cap](float pct) {
            if (cap > 0) {
                const uint64_t used = static_cast<uint64_t>(static_cast<double>(cap) * (static_cast<double>(pct) / 100.0));
                return fmt_bytes(used) + " (" + fmt_percent(pct, 0) + ")";
            }
            return fmt_percent(pct);
        }
    });
}

void paint_gpu_engine_chart(const UiAppState& state, size_t slot, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    std::vector<float> vals(history_window_points(state), 0.0f);
    if (const auto* g = current_gpu(state)) {
        if (const auto* eng = resolve_gpu_slot_engine(state, *g, slot)) {
            vals = pad_history(eng->history, history_window_points(state));
        } else if (slot == 0) {
            vals = pad_history(g->overall_history, history_window_points(state));
        }
    }
    std::vector<VectorSeries> series{{std::move(vals), perf_metric_color(kPerfColorGpu), 1.15f, true, false}};
    paint_frozen_or_live(state, "perf:gpu_slot:" + std::to_string(slot), ctx,
                         ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, 100.0f, perf_metric_color(kPerfColorGpu), 6, 5, -1,
                         [&state, slot](ChartInspectState& out) { populate_gpu_slot_inspect(state, slot, out); });
}

void paint_gpu_focus_chart(const UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    std::vector<float> vals(history_window_points(state), 0.0f);
    if (const auto* g = current_gpu(state)) {
        std::string wanted = state.gpu_focus_engine.get();
        const ktm::GpuEngineUsage* found = nullptr;
        for (const auto& e : g->engines) {
            if (e.name == wanted) { found = &e; break; }
        }
        if (!found && !g->engines.empty()) found = &g->engines[0];
        vals = found ? pad_history(found->history, history_window_points(state)) : pad_history(g->overall_history, history_window_points(state));
    }
    std::vector<VectorSeries> series{{std::move(vals), perf_metric_color(kPerfColorGpu), 1.5f, true, false}};
    paint_frozen_or_live(state, "perf:gpu_focus", ctx,
                         ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, 100.0f, perf_metric_color(kPerfColorGpu), 10, 10, -1,
                         [&state](ChartInspectState& out) { populate_gpu_focus_inspect(state, out); });
}

void paint_gpu_mem_single_chart(const UiAppState& state, bool dedicated, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    const uint32_t col = dedicated ? perf_metric_color(kPerfColorGpu) : perf_metric_color(kPerfColorCpu);
    std::vector<float> vals(history_window_points(state), 0.0f);
    if (const auto* g = current_gpu(state)) {
        vals = pad_history(dedicated ? g->dedicated_mem_history : g->shared_mem_history, history_window_points(state));
    }
    std::vector<VectorSeries> series{{std::move(vals), col, 1.15f, true, false}};
    paint_frozen_or_live(state, dedicated ? "perf:gpu_ded" : "perf:gpu_shared", ctx,
                         ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                         series, 100.0f, col, 10, 3, -1,
                         [&state, dedicated](ChartInspectState& out) { populate_gpu_mem_inspect(state, dedicated, out); });
}

void paint_gpu_engine_list(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    const auto* g = current_gpu(state);
    if (!g || sz.x < 60.0f || sz.y < 40.0f) return;
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color primary = theme.colors.text_primary;
    const ktui::Color muted = theme.colors.text_secondary;
    const ktui::Color track = theme.is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                            : ktui::Color{0.0f, 0.0f, 0.0f, 0.08f};
    const ktui::Color fill = color_hex(perf_metric_color(kPerfColorGpu), 0.85f);

    float y = 6.0f;
    const float row_h = 28.0f;
    for (const auto& e : g->engines) {
        if (y + row_h > sz.y) break;
        ctx.draw_text(e.name, ktui::PointF{4.0f, y + 4.0f}, 12.5f, primary);
        char pbuf[24]{};
        std::snprintf(pbuf, sizeof(pbuf), "%.1f%%", e.utilization_percent);
        ctx.draw_text(pbuf, ktui::PointF{165.0f, y + 4.0f}, 12.0f, muted, ktui::FontWeight::Regular, false, "", true);

        const float bx = 228.0f;
        const float bw = std::max(40.0f, sz.x - bx - 12.0f);
        ctx.draw_rect(ktui::Rect::from_xywh(bx, y + 8.0f, bw, 10.0f), track, 3.0f, 0.0f);
        float fw = bw * static_cast<float>(std::clamp(e.utilization_percent / 100.0, 0.0, 1.0));
        if (fw > 1.0f) {
            ctx.draw_rect(ktui::Rect::from_xywh(bx, y + 8.0f, fw, 10.0f), fill, 3.0f, 0.0f);
        }
        y += row_h;
    }
}

void populate_cpu_core_inspect(const UiAppState& state, int idx, ChartInspectState& out) {
    if (!state.snapshot) return;
    const auto& cpu = state.snapshot->performance.cpu;
    if (idx < 0 || static_cast<size_t>(idx) >= cpu.per_core_history.size()) return;
    const bool show_kern = state.cpu_show_kernel_times.get();
    out.max_val = 100.0f;
    out.accent_rgb = perf_metric_color(kPerfColorCpu);
    out.grid_cols = 6;
    out.grid_rows = 5;
    std::string core_lbl = "CPU " + std::to_string(idx);
    out.frozen_series.push_back({core_lbl, pad_history(cpu.per_core_history[static_cast<size_t>(idx)], history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.05f, true, false, fmt_pct_fn()});
    if (show_kern && static_cast<size_t>(idx) < cpu.per_core_kernel_history.size()) {
        out.frozen_series.push_back({KTMT("Kernel times"), pad_history(cpu.per_core_kernel_history[static_cast<size_t>(idx)], history_window_points(state)), 0xD83B01, 1.0f, true, true, fmt_pct_fn()});
    }
}

void handle_cpu_grid_inspect(UiAppState& state, const ktui::PointerEvent& ev, ktui::Vec2 sz, bool pinned) {
    if (!state.snapshot || sz.x < 60.0f || sz.y < 60.0f) return;
    const auto& cpu = state.snapshot->performance.cpu;
    const int n = static_cast<int>(cpu.per_core_history.size());
    if (n <= 0) return;

    const int cols = (n <= 4) ? n : ((n <= 16) ? 4 : ((n <= 20) ? 5 : ((n <= 24) ? 6 : 8)));
    const int rows = (n + cols - 1) / cols;
    const float gap = 4.0f;
    const float cw = (sz.x - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float ch = (std::max(40.0f, sz.y) - gap * static_cast<float>(rows - 1)) / static_cast<float>(rows);

    const int c = std::clamp(static_cast<int>(ev.local_position.x / (cw + gap)), 0, cols - 1);
    const int r = std::clamp(static_cast<int>(ev.local_position.y / (ch + gap)), 0, rows - 1);
    const int idx = r * cols + c;
    if (idx < 0 || idx >= n) return;

    const float cell_x = static_cast<float>(c) * (cw + gap);
    const float cell_y = static_cast<float>(r) * (ch + gap);
    const ktui::PointF rel_pos{ev.local_position.x - cell_x, ev.local_position.y - cell_y};

    begin_or_update_chart_inspect(
        state, "perf:cpu_cores", rel_pos, ktui::Vec2{cw, ch},
        [&state, idx](ChartInspectState& out) { populate_cpu_core_inspect(state, idx, out); },
        idx,
        pinned);
}

void paint_cpu_logical_grid(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (!state.snapshot || sz.x < 60.0f || sz.y < 60.0f) return;
    const auto& cpu = state.snapshot->performance.cpu;
    const auto& theme = ktui::ThemeContext::current();

    const int n = static_cast<int>(cpu.per_core_history.size());
    if (n <= 0) return;

    const int cols = (n <= 4) ? n : ((n <= 16) ? 4 : ((n <= 20) ? 5 : ((n <= 24) ? 6 : 8)));
    const int rows = (n + cols - 1) / cols;
    const float top_y = 0.0f;
    const float gap = 4.0f;
    const float avail_h = std::max(40.0f, sz.y - top_y);
    const float cw = (sz.x - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float ch = (avail_h - gap * static_cast<float>(rows - 1)) / static_cast<float>(rows);

    const bool show_kern = state.cpu_show_kernel_times.get();
    const bool inspect_cores = state.chart_inspect.active && state.chart_inspect.chart_id == "perf:cpu_cores";
    const bool inspect_pinned = inspect_cores && state.chart_inspect.pinned;
    const float phase = inspect_pinned ? state.chart_inspect.frozen_phase : state.chart_scroll_phase.get();
    for (int i = 0; i < n; ++i) {
        int r = i / cols;
        int c = i % cols;
        ktui::Rect cell = ktui::Rect::from_xywh(
            static_cast<float>(c) * (cw + gap),
            top_y + static_cast<float>(r) * (ch + gap),
            cw, ch);
        std::vector<VectorSeries> series;
        series.push_back({pad_history(cpu.per_core_history[static_cast<size_t>(i)], history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.05f, true, false});
        if (show_kern && static_cast<size_t>(i) < cpu.per_core_kernel_history.size()) {
            series.push_back({pad_history(cpu.per_core_kernel_history[static_cast<size_t>(i)], history_window_points(state)), 0xD83B01, 1.0f, true, true});
        }
        if (inspect_cores && state.chart_inspect.sub_index == i) {
            paint_frozen_or_live(state, "perf:cpu_cores", ctx, cell, series, 100.0f,
                                 perf_metric_color(kPerfColorCpu), 6, 5, i,
                                 [&state, i](ChartInspectState& out) { populate_cpu_core_inspect(state, i, out); });
            continue;
        }
        draw_win11_waveform(ctx, cell, series, 100.0f, perf_metric_color(kPerfColorCpu), theme.is_dark, 6, 5, phase);
    }
}

void paint_memory_composition_bar(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (!state.snapshot || sz.x < 40.0f || sz.y < 24.0f) return;
    const auto& mem = state.snapshot->performance.memory;
    const auto& theme = ktui::ThemeContext::current();
    ctx.draw_text(KTMT("Memory composition"), ktui::PointF{0.0f, 0.0f}, 11.5f, theme.colors.text_secondary);

    const ktui::Rect bar = ktui::Rect::from_xywh(0.0f, 18.0f, sz.x, std::max(18.0f, sz.y - 20.0f));
    const double total = static_cast<double>(std::max<uint64_t>(1, mem.total_physical_bytes));
    ctx.draw_rect(bar, theme.is_dark ? ktui::Color{0.085f, 0.09f, 0.10f, 0.90f} : ktui::Color{1, 1, 1, 0.95f}, 0.0f, 0.0f);

    float w_use = static_cast<float>(static_cast<double>(mem.in_use_bytes) / total) * sz.x;
    float w_mod = static_cast<float>(static_cast<double>(mem.modified_bytes) / total) * sz.x;
    float w_stb = static_cast<float>(static_cast<double>(mem.standby_bytes) / total) * sz.x;
    float cx = 0.0f;
    if (w_use > 1.0f) {
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_use, sz.x - cx), bar.height()), color_hex(perf_metric_color(kPerfColorMem), 0.55f));
        cx += w_use;
    }
    if (w_mod > 1.0f && cx < sz.x) {
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_mod, sz.x - cx), bar.height()), color_hex(0xE89B3C, 0.60f));
        cx += w_mod;
    }
    if (w_stb > 1.0f && cx < sz.x) {
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_stb, sz.x - cx), bar.height()), color_hex(perf_metric_color(kPerfColorCpu), 0.35f));
    }
    ctx.draw_rect(bar, color_hex(perf_metric_color(kPerfColorMem), 0.70f), 0.0f, 1.0f);
}

// Borderless Win11/Argus bottom metrics & hardware specs panel (locale-safe dynamic text measurement)
void paint_win11_stats_panel(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (!state.snapshot || sz.x < 100.0f || sz.y < 60.0f) return;
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color primary = theme.colors.text_primary;
    const ktui::Color muted = theme.colors.text_secondary;

    struct KpiItem {
        const char* label;
        std::string val;
    };
    struct SpecItem {
        const char* key;
        std::string val;
    };

    float left_max_x = 0.0f;
    auto draw_kpi_row = [&](float y, const std::vector<KpiItem>& row) {
        float x = 0.0f;
        for (size_t i = 0; i < row.size(); ++i) {
            const float lw = ktui::TextMeasure::measure_width(row[i].label, 11.5f);
            const float vw = ktui::TextMeasure::measure_width(row[i].val, 19.0f);
            const float w = std::max({56.0f, lw, vw});
            ctx.draw_text(row[i].label, ktui::PointF{x, y}, 11.5f, muted);
            ctx.draw_text(row[i].val, ktui::PointF{x, y + 16.0f}, 19.0f, primary, ktui::FontWeight::Regular, false, "", true);
            x += w;
            left_max_x = std::max(left_max_x, x);
            if (i + 1 < row.size()) {
                x += 22.0f;
            }
        }
    };

    std::vector<SpecItem> specs;
    bool has_signal_row = false;
    uint32_t signal_strength = 0;

    char buf[96]{};
    if (sel == "cpu") {
        std::vector<KpiItem> row0;
        std::snprintf(buf, sizeof(buf), "%.0f%%", perf.cpu.total_utilization);
        row0.push_back({KTMT("Utilization"), buf});
        std::snprintf(buf, sizeof(buf), "%.2f GHz", perf.cpu.current_speed_ghz);
        row0.push_back({KTMT("Speed"), buf});
        if (perf.cpu.power_watts >= 0.0) {
            std::snprintf(buf, sizeof(buf), "%.1f W", perf.cpu.power_watts);
            row0.push_back({KTMT("Power"), buf});
        }
        draw_kpi_row(0.0f, row0);

        draw_kpi_row(52.0f, {
            {KTMT("Processes"), std::to_string(perf.cpu.process_count)},
            {KTMT("Threads"), std::to_string(perf.cpu.thread_count)},
            {KTMT("Handles"), std::to_string(perf.cpu.handle_count)}
        });
        draw_kpi_row(104.0f, {
            {KTMT("Uptime"), fmt_uptime(perf.cpu.uptime_seconds)}
        });

        std::snprintf(buf, sizeof(buf), "%.2f GHz", perf.cpu.base_speed_ghz);
        specs.push_back({KTMT("Base speed:"), buf});
        specs.push_back({KTMT("Sockets:"), std::to_string(perf.cpu.sockets)});
        std::string cores_str = std::to_string(perf.cpu.physical_cores);
        if (perf.cpu.p_cores > 0 && perf.cpu.e_cores > 0) {
            cores_str += " (" + std::to_string(perf.cpu.p_cores) + "P + " + std::to_string(perf.cpu.e_cores) + "E)";
        }
        specs.push_back({KTMT("Cores:"), std::move(cores_str)});
        specs.push_back({KTMT("Logical processors:"), std::to_string(perf.cpu.logical_processors)});
        specs.push_back({KTMT("Virtualization:"), perf.cpu.virtualization_enabled ? KTMT("Enabled") : KTMT("Disabled")});
        specs.push_back({KTMT("VBS:"), perf.cpu.vbs_enabled ? KTMT("Enabled") : KTMT("Disabled")});
        specs.push_back({KTMT("L1 cache:"), fmt_bytes(perf.cpu.l1_cache_bytes)});
        specs.push_back({KTMT("L2 cache:"), fmt_bytes(perf.cpu.l2_cache_bytes)});
        specs.push_back({KTMT("L3 cache:"), fmt_bytes(perf.cpu.l3_cache_bytes)});
    } else if (sel == "mem") {
        draw_kpi_row(0.0f, {
            {KTMT("In use"), fmt_bytes(perf.memory.in_use_bytes)},
            {KTMT("Available"), fmt_bytes(perf.memory.available_bytes)},
            {KTMT("Standby"), fmt_bytes(perf.memory.standby_bytes)}
        });
        draw_kpi_row(52.0f, {
            {KTMT("Committed"), fmt_bytes(perf.memory.committed_bytes) + "/" + fmt_bytes(perf.memory.commit_limit_bytes)},
            {KTMT("Free"), fmt_bytes(perf.memory.free_bytes)}
        });
        draw_kpi_row(104.0f, {
            {KTMT("Cached"), fmt_bytes(perf.memory.cached_bytes)},
            {KTMT("Paged pool"), fmt_bytes(perf.memory.paged_pool_bytes)}
        });

        if (!perf.memory.memory_type.empty()) {
            specs.push_back({KTMT("Memory type:"), perf.memory.memory_type});
        }
        specs.push_back({KTMT("Speed:"), std::to_string(perf.memory.speed_mts) + " MT/s"});
        specs.push_back({KTMT("Slots used:"), std::to_string(perf.memory.slots_used) + " / " + std::to_string(perf.memory.slots_total)});
        specs.push_back({KTMT("Form factor:"), perf.memory.form_factor});
        specs.push_back({KTMT("Hardware reserved:"), fmt_bytes(perf.memory.hardware_reserved_bytes)});
        specs.push_back({KTMT("Non-paged pool:"), fmt_bytes(perf.memory.non_paged_pool_bytes)});
        specs.push_back({KTMT("Modified:"), fmt_bytes(perf.memory.modified_bytes)});
    } else if (sel == "battery") {
        const auto& b = perf.battery;
        std::snprintf(buf, sizeof(buf), "%.1f W", std::abs(b.power_watts));
        draw_kpi_row(0.0f, {
            {KTMT("Current charge"), std::to_string(b.charge_percent) + "%"},
            {b.is_charging ? KTMT("Charge rate") : KTMT("Discharge rate"), buf}
        });
        std::snprintf(buf, sizeof(buf), "%.1f%%", b.health_percent);
        std::string health_s = buf;
        std::snprintf(buf, sizeof(buf), "%.2f V", b.voltage_v);
        draw_kpi_row(52.0f, {
            {KTMT("Battery health"), std::move(health_s)},
            {KTMT("Current voltage"), buf}
        });
        draw_kpi_row(104.0f, {
            {KTMT("Estimated time remaining"), b.estimated_remaining_sec > 0 ? fmt_uptime(b.estimated_remaining_sec) : (b.ac_online ? KTMT("Plugged in") : KTMT("Calculating"))}
        });

        specs.push_back({KTMT("Power status:"), b.is_charging ? KTMT("Charging") : (b.ac_online ? KTMT("Full / AC power") : KTMT("On battery"))});
        specs.push_back({KTMT("Design capacity:"), std::to_string(b.design_capacity_mwh) + " mWh"});
        specs.push_back({KTMT("Full charge capacity:"), std::to_string(b.full_charged_capacity_mwh) + " mWh"});
        specs.push_back({KTMT("Remaining capacity:"), std::to_string(b.remaining_capacity_mwh) + " mWh"});
        specs.push_back({KTMT("Cycle count:"), b.cycle_count > 0 ? std::to_string(b.cycle_count) : "-"});
    } else if (sel == "bluetooth") {
        const auto& bt = perf.bluetooth;
        draw_kpi_row(0.0f, {
            {KTMT("Connected"), std::to_string(bt.connected_count)},
            {KTMT("Paired"), std::to_string(bt.paired_count)}
        });
        draw_kpi_row(54.0f, {
            {KTMT("Connectable"), bt.connectable ? KTMT("Yes") : KTMT("No")},
            {KTMT("Discoverable"), bt.discoverable ? KTMT("Yes") : KTMT("No")}
        });

        specs.push_back({KTMT("Adapter name:"), bt.radio_name.empty() ? "-" : bt.radio_name});
        specs.push_back({KTMT("Bluetooth address:"), bt.radio_address.empty() ? "-" : bt.radio_address});
        specs.push_back({KTMT("Manufacturer:"), bt.manufacturer.empty() ? "-" : bt.manufacturer});
        specs.push_back({KTMT("Radio status:"), bt.radio_on ? KTMT("On") : KTMT("Off")});
    } else if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        if (idx < perf.disks.size()) {
            const auto& d = perf.disks[idx];
            std::snprintf(buf, sizeof(buf), "%.0f%%", d.active_time_percent);
            std::string act_s = buf;
            std::snprintf(buf, sizeof(buf), KTMT("%.1f ms"), d.avg_response_time_ms);
            draw_kpi_row(0.0f, {
                {KTMT("Active time"), std::move(act_s)},
                {KTMT("Average response time"), buf}
            });
            draw_kpi_row(52.0f, {
                {KTMT("Read speed"), fmt_rate_mb(d.read_bytes_per_sec)},
                {KTMT("Write speed"), fmt_rate_mb(d.write_bytes_per_sec)}
            });
            if (d.temperature_c >= 0.0) {
                std::snprintf(buf, sizeof(buf), "%.0f °C", d.temperature_c);
                draw_kpi_row(104.0f, {
                    {KTMT("Disk temperature"), buf}
                });
            }

            specs.push_back({KTMT("Capacity:"), fmt_bytes(d.capacity_bytes)});
            specs.push_back({KTMT("Formatted:"), fmt_bytes(d.formatted_bytes)});
            specs.push_back({KTMT("System disk:"), d.is_system_disk ? KTMT("Yes") : KTMT("No")});
            specs.push_back({KTMT("Page file:"), d.has_page_file ? KTMT("Yes") : KTMT("No")});
            specs.push_back({KTMT("Type:"), disk_media_label(d)});
            if (const char* bus_name = disk_bus_type_name(d.bus_type)) {
                specs.push_back({KTMT("Bus type:"), bus_name});
            }
            specs.push_back({KTMT("SMART status:"), d.smart_healthy ? KTMT("Healthy") : KTMT("Warning")});
        }
    } else if (sel.rfind("net:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) {
            const auto& n = perf.networks[idx];
            draw_kpi_row(0.0f, {
                {KTMT("Send"), fmt_net_mbps(n.send_bps)},
                {KTMT("Receive"), fmt_net_mbps(n.recv_bps)}
            });

            specs.push_back({KTMT("Adapter name:"), n.name.empty() ? "-" : n.name});
            if (!n.ssid.empty()) {
                specs.push_back({"SSID:", n.ssid});
            }
            specs.push_back({KTMT("Connection type:"), n.connection_type});
            specs.push_back({KTMT("Link speed:"), fmt_net_mbps(static_cast<double>(n.link_speed_bps))});
            specs.push_back({KTMT("IPv4 address:"), n.ipv4_address.empty() ? "-" : n.ipv4_address});
            specs.push_back({KTMT("IPv6 address:"), n.ipv6_address.empty() ? "-" : n.ipv6_address});
            if (!n.ssid.empty() || n.signal_strength > 0) {
                has_signal_row = true;
                signal_strength = n.signal_strength;
            }
        }
    } else if (const auto* g = current_gpu(state)) {
        std::vector<KpiItem> row0;
        std::snprintf(buf, sizeof(buf), "%.0f%%", g->overall_utilization);
        row0.push_back({KTMT("Utilization"), buf});
        row0.push_back({KTMT("Dedicated GPU memory"),
                        fmt_bytes(g->dedicated_used_bytes) + "/" + fmt_bytes(g->dedicated_total_bytes)});
        row0.push_back({KTMT("Shared GPU memory"),
                        fmt_bytes(g->shared_used_bytes) + "/" + fmt_bytes(g->shared_total_bytes)});
        draw_kpi_row(0.0f, row0);

        std::vector<KpiItem> row1;
        const uint64_t total_vram_used = g->dedicated_used_bytes + g->shared_used_bytes;
        const uint64_t total_vram_cap = g->dedicated_total_bytes + g->shared_total_bytes;
        row1.push_back({KTMT("GPU memory"), fmt_bytes(total_vram_used) + "/" + fmt_bytes(total_vram_cap)});

        if (g->temperature_c >= 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f °C", g->temperature_c);
            row1.push_back({KTMT("GPU temperature"), buf});
        } else {
            row1.push_back({KTMT("GPU temperature"), KTMT("None")});
        }

        if (g->power_watts >= 0.0) {
            if (g->power_watts > 0.0 && g->power_watts < 1.0) {
                std::snprintf(buf, sizeof(buf), "%.2f W", g->power_watts);
            } else {
                std::snprintf(buf, sizeof(buf), "%.1f W", g->power_watts);
            }
            row1.push_back({KTMT("Power"), buf});
        }
        draw_kpi_row(52.0f, row1);

        std::vector<KpiItem> row2;
        if (g->core_clock_mhz > 0) {
            row2.push_back({KTMT("Core clock"), std::to_string(g->core_clock_mhz) + " MHz"});
        }
        if (g->mem_clock_mhz > 0) {
            row2.push_back({KTMT("Memory clock"), std::to_string(g->mem_clock_mhz) + " MHz"});
        }
        if (!row2.empty()) {
            draw_kpi_row(104.0f, row2);
        }

        specs.push_back({KTMT("Driver version:"), g->driver_version.empty() ? "-" : g->driver_version});
        if (!g->driver_date.empty()) specs.push_back({KTMT("Driver date:"), g->driver_date});
        specs.push_back({KTMT("DirectX version:"), g->directx_version.empty() ? "DirectX 12" : g->directx_version});
        if (!g->physical_location.empty()) specs.push_back({KTMT("Physical location:"), g->physical_location});
        if (!g->power_source.empty()) specs.push_back({KTMT("Power source:"), g->power_source});
        if (g->power_limit_watts > 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f W", g->power_limit_watts);
            specs.push_back({KTMT("Power limit:"), buf});
        }
        if (g->max_temp_c > 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f °C", g->max_temp_c);
            specs.push_back({KTMT("Max temperature:"), buf});
        }
        if (g->max_core_clock_mhz > 0) {
            specs.push_back({KTMT("Max core clock:"), std::to_string(g->max_core_clock_mhz) + " MHz"});
        }
    }

    // Dynamically measure spec keys so long English / European labels never collide with values or left KPIs
    float max_key_w = 88.0f;
    for (const auto& sp : specs) {
        max_key_w = std::max(max_key_w, ktui::TextMeasure::measure_width(sp.key, 12.0f));
    }
    if (has_signal_row) {
        max_key_w = std::max(max_key_w, ktui::TextMeasure::measure_width(KTMT("Signal strength:"), 12.0f));
    }
    const float right_x = std::max(left_max_x + 28.0f, std::clamp(sz.x * 0.45f, 270.0f, 380.0f));
    const float val_x = right_x + max_key_w + 14.0f;

    for (size_t i = 0; i < specs.size(); ++i) {
        const float y = static_cast<float>(i) * 20.0f;
        ctx.draw_text(specs[i].key, ktui::PointF{right_x, y}, 12.0f, muted);
        ctx.draw_text(specs[i].val, ktui::PointF{val_x, y}, 12.0f, primary, ktui::FontWeight::Regular, false, "", true);
    }
    if (has_signal_row) {
        const float sy = static_cast<float>(specs.size()) * 20.0f;
        ctx.draw_text(KTMT("Signal strength:"), ktui::PointF{right_x, sy}, 12.0f, muted);
        const int bars = static_cast<int>(std::clamp((signal_strength + 19u) / 20u, 0u, 5u));
        const ktui::Color bar_on = color_hex(perf_metric_color(kPerfColorNet));
        const ktui::Color bar_off = theme.is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.16f}
                                                  : ktui::Color{0.0f, 0.0f, 0.0f, 0.16f};
        for (int b = 0; b < 5; ++b) {
            const float bh = 3.0f + static_cast<float>(b) * 2.4f;
            const float bx = val_x + static_cast<float>(b) * 5.0f;
            const float by = sy + 14.0f - bh;
            ctx.draw_rect(ktui::Rect::from_xywh(bx, by, 3.0f, bh), (b < bars) ? bar_on : bar_off, 0.5f, 0.0f);
        }
        ctx.draw_text(std::to_string(signal_strength) + "%",
                      ktui::PointF{val_x + 30.0f, sy}, 12.0f, primary, ktui::FontWeight::Regular, false, "", true);
    }
}

bool is_single_chart_mode(const std::string& sel, bool logical_cores) {
    if (sel == "cpu") return !logical_cores;
    return sel == "battery" || sel.rfind("net:", 0) == 0;
}

} // namespace

ktui::WidgetPtr build_performance_page(UiAppState& state) {
    const int density = std::clamp(state.ui_density.get(), 0, 2);
    const float mini_w = (density == 0) ? 48.0f : ((density == 2) ? 62.0f : 56.0f);
    const float mini_h = (density == 0) ? 32.0f : ((density == 2) ? 44.0f : 40.0f);
    const float card_pad_v = (density == 0) ? 4.0f : ((density == 2) ? 8.0f : 6.0f);
    const float card_pad_h = (density == 0) ? 6.0f : ((density == 2) ? 10.0f : 8.0f);
    const float card_gap = (density == 0) ? 1.0f : ((density == 2) ? 4.0f : 2.0f);

    struct SidebarDragState {
        std::string active_key;
        ktui::Vec2 start_pos{0.0f, 0.0f};
        bool dragging = false;
        bool handlers_installed = false;
        std::vector<std::string> current_keys;
    };
    auto drag_state = std::make_shared<SidebarDragState>();

    auto make_device_card = [&state, drag_state, mini_w, mini_h, card_pad_v, card_pad_h](std::string key, std::string title, uint32_t accent_rgb,
                                std::function<std::vector<float>(const ktm::PerformanceSnapshot&)> hist_fn,
                                std::function<std::string(const ktm::PerformanceSnapshot&)> line1_fn,
                                std::function<std::string(const ktm::PerformanceSnapshot&)> line2_fn) -> ktui::WidgetPtr {
        const bool is_net_card = (key.rfind("net:", 0) == 0);
        const bool is_bt_card = (key == "bluetooth");
        return ktui::ContextMenuArea {
            ktui::Box {
                ktui::HStack {
                    ktui::Canvas([&state, accent_rgb, hist_fn, is_net_card, is_bt_card](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                        std::vector<float> vals(sidebar_history_window_points(state), 0.0f);
                        float max_v = is_bt_card ? 4.0f : (is_net_card ? 10.0f : 100.0f);
                        if (state.snapshot) {
                            vals = hist_fn(state.snapshot->performance);
                            for (float v : vals) {
                                if (v > max_v) max_v = is_net_card ? (v * 1.15f) : v;
                            }
                        }
                        std::vector<VectorSeries> series{{std::move(vals), accent_rgb, 1.05f, true, false}};
                        draw_win11_waveform(ctx, ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y),
                                            series, max_v, accent_rgb, ktui::ThemeContext::current().is_dark, 0, 0, 0.0f);
                    })
                    .width(mini_w)
                    .height(mini_h)
                    .corner_radius(0.0f)
                    .border_width(0.0f)
                    .background_color(ktui::Color::transparent())
                    .border_color(ktui::Color::transparent())
                    .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); }),

                    ktui::Expanded {
                        ktui::VStack {
                            ktui::Text(title)
                                .font_size(13.0f)
                                .font_weight(ktui::FontWeight::SemiBold)
                                .overflow(ktui::TextOverflow::Ellipsis),
                            ktui::Text("...")
                                .font_size(11.0f)
                                .tabular_nums(true)
                                .overflow(ktui::TextOverflow::Ellipsis)
                                .color(ktui::ThemeContext::current().colors.text_secondary)
                                .bind(state.rev, [&state, line1_fn](ktui::RenderText& t, uint64_t) {
                                    if (state.snapshot) t.set_text(line1_fn(state.snapshot->performance));
                                }),
                            ktui::Text("")
                                .font_size(11.0f)
                                .tabular_nums(true)
                                .overflow(ktui::TextOverflow::Ellipsis)
                                .color(ktui::ThemeContext::current().colors.text_secondary)
                                .bind(state.rev, [&state, line2_fn](ktui::RenderText& t, uint64_t) {
                                    if (state.snapshot && line2_fn) t.set_text(line2_fn(state.snapshot->performance));
                                })
                        }
                        .align_items(ktui::AlignItems::Stretch)
                        .spacing(1.0f)
                    }
                }
                .spacing(10.0f)
                .align_items(ktui::AlignItems::Center)
            }
            .corner_radius(4.0f)
            .padding(card_pad_v, card_pad_h)
            .pointer_reveal(true)
            .bind(state.perf_selected, [key, accent_rgb, drag_state](ktui::RenderDecoratedBox& b, const std::string& cur) {
                const bool dark = ktui::ThemeContext::current().is_dark;
                if (cur == key) {
                    b.set_background_color(dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                                : ktui::Color{0.0f, 0.0f, 0.0f, 0.06f});
                } else {
                    b.set_background_color(ktui::Color::transparent());
                }
                if (drag_state->dragging && drag_state->active_key == key) {
                    b.set_border_width(1.5f);
                    b.set_border_color(color_hex(accent_rgb, 0.85f));
                } else {
                    b.set_border_width(0.0f);
                    b.set_border_color(ktui::Color::transparent());
                }
            })
            .bind(state.perf_sidebar_order_rev, [key, accent_rgb, drag_state](ktui::RenderDecoratedBox& b, uint64_t) {
                if (drag_state->dragging && drag_state->active_key == key) {
                    b.set_border_width(1.5f);
                    b.set_border_color(color_hex(accent_rgb, 0.85f));
                } else {
                    b.set_border_width(0.0f);
                    b.set_border_color(ktui::Color::transparent());
                }
            })
            .on_click([&state, key, drag_state]() {
                if (drag_state->dragging) return;
                state.perf_selected.set(key);
                clear_chart_inspect(state);
            })
        }
        .items_builder([&state, key]() -> std::vector<ktui::MenuFlyoutItem> {
            state.perf_selected.set(key);
            std::vector<ktui::MenuFlyoutItem> items;
            if (key == "battery") {
                auto plans = ktm::SystemController::list_power_plans();
                if (!plans.empty()) {
                    std::vector<ktui::MenuFlyoutItem> plan_items;
                    plan_items.reserve(plans.size());
                    for (const auto& plan : plans) {
                        std::string guid = plan.guid;
                        std::string name = plan.name;
                        plan_items.push_back(
                            ktui::MenuFlyoutItem(name)
                                .radio(true)
                                .checked(plan.active)
                                .on_click([guid, name]() {
                                    notify_status(
                                        std::string(KTMT("Power plan")) + ": " + name,
                                        ktm::SystemController::set_active_power_plan(guid));
                                }));
                    }
                    items.push_back(ktui::MenuFlyoutItem(KTMT("Power plan")).sub_items(std::move(plan_items)));
                    items.push_back(ktui::MenuFlyoutItem::separator());
                }
            }
            items.push_back(make_update_speed_submenu(state));
            items.push_back(make_time_span_submenu(state, state.chart_time_span_sec, 900));
            return items;
        });
    };

    auto is_net_visible = [&state](const ktm::NetworkAdapterPerformance& n) -> bool {
        return state.show_virtual_network_adapters.get() || !n.is_virtual;
    };

    auto build_sidebar_sig = [&state, is_net_visible](const ktm::PerformanceSnapshot& p) -> std::string {
        const bool show_virt = state.show_virtual_network_adapters.get();
        std::string net_sig = show_virt ? "v1:" : "v0:";
        size_t connected_count = 0;
        for (size_t i = 0; i < p.networks.size(); ++i) {
            if (p.networks[i].connected && is_net_visible(p.networks[i])) {
                ++connected_count;
                net_sig += std::to_string(i) + ":" + p.networks[i].name + ",";
            }
        }
        if (connected_count == 0) {
            for (size_t i = 0; i < p.networks.size(); ++i) {
                if (is_net_visible(p.networks[i])) {
                    net_sig += "d" + std::to_string(i) + ":" + p.networks[i].name + ",";
                }
            }
        }
        std::string disk_sig = std::to_string(p.disks.size()) + ":";
        for (const auto& dsk : p.disks) disk_sig += std::to_string(dsk.index) + ",";
        return "ord" + std::to_string(state.perf_sidebar_order_rev.get()) + "|" +
               disk_sig + "|" +
               net_sig + "|" +
               std::to_string(p.networks.size()) + "|" +
               std::to_string(p.gpus.size()) + "|" +
               std::to_string(p.npus.size()) + "|" +
               (p.battery.present ? "1" : "0") + "|" +
               (p.bluetooth.present ? "1" : "0");
    };

    auto build_sidebar_stack = [&state, drag_state, make_device_card, card_gap, is_net_visible]() -> ktui::WidgetPtr {
        std::vector<std::pair<std::string, ktui::WidgetPtr>> raw_items;
        auto push_card = [&](std::string key, std::string title, uint32_t accent_rgb,
                             std::function<std::vector<float>(const ktm::PerformanceSnapshot&)> hist_fn,
                             std::function<std::string(const ktm::PerformanceSnapshot&)> line1_fn,
                             std::function<std::string(const ktm::PerformanceSnapshot&)> line2_fn) {
            auto w = make_device_card(key, std::move(title), accent_rgb,
                                      std::move(hist_fn), std::move(line1_fn), std::move(line2_fn));
            raw_items.emplace_back(std::move(key), std::move(w));
        };
        push_card(
            "cpu", "CPU", perf_metric_color(kPerfColorCpu),
            [&state](const ktm::PerformanceSnapshot& p) { return pad_history(p.cpu.total_history, sidebar_history_window_points(state)); },
            [](const ktm::PerformanceSnapshot& p) {
                char b[64]{};
                if (p.cpu.power_watts >= 0.0) {
                    std::snprintf(b, sizeof(b), "%.0f%% %.2f GHz %.1f W",
                                  p.cpu.total_utilization, p.cpu.current_speed_ghz, p.cpu.power_watts);
                } else {
                    std::snprintf(b, sizeof(b), "%.0f%% %.2f GHz", p.cpu.total_utilization, p.cpu.current_speed_ghz);
                }
                return std::string(b);
            },
            nullptr);

        push_card(
            "mem", KTMT("Memory"), perf_metric_color(kPerfColorMem),
            [&state](const ktm::PerformanceSnapshot& p) { return pad_history(p.memory.history, sidebar_history_window_points(state)); },
            [](const ktm::PerformanceSnapshot& p) {
                char b[64]{};
                std::snprintf(b, sizeof(b), "%s/%s (%.0f%%)",
                              fmt_bytes(p.memory.in_use_bytes).c_str(),
                              fmt_bytes(p.memory.total_physical_bytes).c_str(),
                              p.memory.utilization_percent);
                return std::string(b);
            },
            nullptr);

        if (state.snapshot) {
            const auto& perf = state.snapshot->performance;
            for (size_t i = 0; i < perf.disks.size(); ++i) {
                push_card(
                    "disk:" + std::to_string(i), format_disk_title(perf.disks[i]), perf_metric_color(kPerfColorDisk),
                    [i, &state](const ktm::PerformanceSnapshot& p) {
                        const size_t n = sidebar_history_window_points(state);
                        return (i < p.disks.size()) ? pad_history(p.disks[i].active_history, n) : std::vector<float>(n, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.disks.size()) return "";
                        std::string s = disk_media_label(p.disks[i]) + " " + fmt_percent(p.disks[i].active_time_percent, 0);
                        if (p.disks[i].temperature_c >= 0.0) {
                            char tb[24]{};
                            std::snprintf(tb, sizeof(tb), " %.0f °C", p.disks[i].temperature_c);
                            s += tb;
                        }
                        return s;
                    },
                    nullptr);
            }
            // Show active (connected) network adapters, honoring the virtual adapter setting
            size_t shown_nets = 0;
            for (size_t i = 0; i < perf.networks.size(); ++i) {
                if (!perf.networks[i].connected || !is_net_visible(perf.networks[i])) continue;
                ++shown_nets;
                push_card(
                    "net:" + std::to_string(i), perf.networks[i].name, perf_metric_color(kPerfColorNet),
                    [i, &state](const ktm::PerformanceSnapshot& p) {
                        const size_t n = sidebar_history_window_points(state);
                        return (i < p.networks.size()) ? pad_history(p.networks[i].recv_kbps_history, n) : std::vector<float>(n, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.networks.size()) return "";
                        return p.networks[i].ssid.empty() ? p.networks[i].description : p.networks[i].ssid;
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.networks.size()) return "";
                        return "↓ " + fmt_net_mbps(p.networks[i].recv_bps) + "  ↑ " + fmt_net_mbps(p.networks[i].send_bps);
                    });
            }
            if (shown_nets == 0 && !perf.networks.empty()) {
                for (size_t i = 0; i < perf.networks.size(); ++i) {
                    if (!is_net_visible(perf.networks[i])) continue;
                    push_card(
                        "net:" + std::to_string(i), perf.networks[i].name, perf_metric_color(kPerfColorNet),
                        [i, &state](const ktm::PerformanceSnapshot& p) {
                            const size_t n = sidebar_history_window_points(state);
                            return (i < p.networks.size()) ? pad_history(p.networks[i].recv_kbps_history, n) : std::vector<float>(n, 0.0f);
                        },
                        [i](const ktm::PerformanceSnapshot& p) -> std::string {
                            return (i < p.networks.size()) ? p.networks[i].description : "";
                        },
                        [](const ktm::PerformanceSnapshot&) -> std::string { return KTMT("Not connected"); });
                }
            }
            for (size_t i = 0; i < perf.gpus.size(); ++i) {
                push_card(
                    "gpu:" + std::to_string(i), "GPU " + std::to_string(perf.gpus[i].index), perf_metric_color(kPerfColorGpu),
                    [i, &state](const ktm::PerformanceSnapshot& p) {
                        const size_t n = sidebar_history_window_points(state);
                        return (i < p.gpus.size()) ? pad_history(p.gpus[i].overall_history, n) : std::vector<float>(n, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        return (i < p.gpus.size()) ? p.gpus[i].name : "";
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.gpus.size()) return "";
                        const auto& g = p.gpus[i];
                        char b[64]{};
                        if (g.temperature_c >= 0.0 && g.power_watts >= 0.0) {
                            std::snprintf(b, sizeof(b), "%.0f%% %.0f °C %.1f W", g.overall_utilization, g.temperature_c, g.power_watts);
                        } else if (g.temperature_c >= 0.0) {
                            std::snprintf(b, sizeof(b), "%.0f%% %.0f °C", g.overall_utilization, g.temperature_c);
                        } else if (g.power_watts >= 0.0) {
                            if (g.power_watts > 0.0 && g.power_watts < 1.0) {
                                std::snprintf(b, sizeof(b), "%.0f%% %.2f W", g.overall_utilization, g.power_watts);
                            } else {
                                std::snprintf(b, sizeof(b), "%.0f%% %.1f W", g.overall_utilization, g.power_watts);
                            }
                        } else {
                            std::snprintf(b, sizeof(b), "%.0f%%", g.overall_utilization);
                        }
                        return b;
                    });
            }
            for (size_t i = 0; i < perf.npus.size(); ++i) {
                push_card(
                    "npu:" + std::to_string(i), "NPU " + std::to_string(perf.npus[i].index), perf_metric_color(kPerfColorNpu),
                    [i, &state](const ktm::PerformanceSnapshot& p) {
                        const size_t n = sidebar_history_window_points(state);
                        return (i < p.npus.size()) ? pad_history(p.npus[i].overall_history, n) : std::vector<float>(n, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        return (i < p.npus.size()) ? p.npus[i].name : "";
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.npus.size()) return "";
                        char b[32]{};
                        std::snprintf(b, sizeof(b), "%.0f%%", p.npus[i].overall_utilization);
                        return b;
                    });
            }
            if (perf.battery.present) {
                push_card(
                    "battery", KTMT("Battery"), perf_metric_color(kPerfColorBattery),
                    [&state](const ktm::PerformanceSnapshot& p) { return pad_history(p.battery.charge_history, sidebar_history_window_points(state)); },
                    [](const ktm::PerformanceSnapshot& p) {
                        std::string s = std::to_string(p.battery.charge_percent) + "% ";
                        s += p.battery.is_charging ? KTMT("Charging") : (p.battery.ac_online ? KTMT("Full") : KTMT("Discharging"));
                        return s;
                    },
                    nullptr);
            }
            if (perf.bluetooth.present) {
                push_card(
                    "bluetooth", KTMT("Bluetooth"), perf_metric_color(kPerfColorBluetooth),
                    [&state](const ktm::PerformanceSnapshot& p) { return pad_history(p.bluetooth.connected_history, sidebar_history_window_points(state)); },
                    [](const ktm::PerformanceSnapshot& p) {
                        return p.bluetooth.radio_name.empty() ? p.bluetooth.manufacturer : p.bluetooth.radio_name;
                    },
                    [](const ktm::PerformanceSnapshot& p) {
                        return std::to_string(p.bluetooth.connected_count) + " " + KTMT("connected") +
                               " / " + std::to_string(p.bluetooth.paired_count) + " " + KTMT("paired");
                    });
            }
        }

        // Apply saved custom order (new/unseen devices are appended in their default order)
        std::vector<ktui::WidgetPtr> sidebar_items;
        sidebar_items.reserve(raw_items.size());
        drag_state->current_keys.clear();
        drag_state->current_keys.reserve(raw_items.size());
        if (!state.perf_sidebar_order.empty()) {
            std::vector<bool> used(raw_items.size(), false);
            for (const auto& saved_key : state.perf_sidebar_order) {
                for (size_t i = 0; i < raw_items.size(); ++i) {
                    if (!used[i] && raw_items[i].first == saved_key) {
                        used[i] = true;
                        drag_state->current_keys.push_back(raw_items[i].first);
                        sidebar_items.push_back(std::move(raw_items[i].second));
                        break;
                    }
                }
            }
            for (size_t i = 0; i < raw_items.size(); ++i) {
                if (!used[i]) {
                    drag_state->current_keys.push_back(raw_items[i].first);
                    sidebar_items.push_back(std::move(raw_items[i].second));
                }
            }
        } else {
            for (auto& kv : raw_items) {
                drag_state->current_keys.push_back(kv.first);
                sidebar_items.push_back(std::move(kv.second));
            }
        }

        return ktui::VStack(std::move(sidebar_items))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(card_gap);
    };

    auto last_dev_sig = std::make_shared<std::string>(
        state.snapshot ? build_sidebar_sig(state.snapshot->performance) : "");
    // Keep rebuilt sidebar WidgetPtr alive so its BindingGroups (perf_selected / rev) never unsubscribe!
    auto sidebar_widget_holder = std::make_shared<ktui::WidgetPtr>();

    auto left_pane = ktui::ScrollView {
        ktui::Box {
            build_sidebar_stack()
        }
        .padding(8.0f, 8.0f)
        .bind(state.rev, [&state, drag_state, build_sidebar_sig, build_sidebar_stack, is_net_visible, last_dev_sig, sidebar_widget_holder](ktui::RenderDecoratedBox& box, uint64_t) {
            if (!drag_state->handlers_installed) {
                drag_state->handlers_installed = true;
                ktui::RenderDecoratedBox* box_ptr = &box;
                box.on_pointer_down = [drag_state, box_ptr](ktui::PointerEvent& ev) {
                    if (ev.button != ktui::PointerButton::Primary) return;
                    ktui::RenderNode* stack_node = box_ptr->first_child();
                    if (!stack_node) return;
                    size_t idx = 0;
                    for (ktui::RenderNode* ch = stack_node->first_child(); ch != nullptr; ch = ch->next_sibling(), ++idx) {
                        if (auto* cb = ch->as_render_box()) {
                            const ktui::Vec2 go = cb->global_offset();
                            const ktui::Vec2 sz = cb->size();
                            if (ev.position.y >= go.y && ev.position.y <= go.y + sz.y &&
                                idx < drag_state->current_keys.size()) {
                                drag_state->active_key = drag_state->current_keys[idx];
                                drag_state->start_pos = ev.position;
                                drag_state->dragging = false;
                                break;
                            }
                        }
                    }
                };
                box.on_pointer_move = [&state, drag_state, box_ptr, build_sidebar_stack, sidebar_widget_holder](ktui::PointerEvent& ev) {
                    if (drag_state->active_key.empty()) return;
                    if (!drag_state->dragging) {
                        if (std::abs(ev.position.y - drag_state->start_pos.y) <= 6.0f) return;
                        drag_state->dragging = true;
                        state.perf_sidebar_order_rev.set(state.perf_sidebar_order_rev.get() + 1);
                    }
                    ktui::RenderNode* stack_node = box_ptr->first_child();
                    if (!stack_node) return;
                    size_t src_idx = drag_state->current_keys.size();
                    for (size_t i = 0; i < drag_state->current_keys.size(); ++i) {
                        if (drag_state->current_keys[i] == drag_state->active_key) {
                            src_idx = i;
                            break;
                        }
                    }
                    if (src_idx >= drag_state->current_keys.size()) return;
                    size_t dst_idx = drag_state->current_keys.size() - 1;
                    size_t idx = 0;
                    for (ktui::RenderNode* ch = stack_node->first_child(); ch != nullptr; ch = ch->next_sibling(), ++idx) {
                        if (auto* cb = ch->as_render_box()) {
                            const float mid_y = cb->global_offset().y + cb->size().y * 0.5f;
                            if (ev.position.y < mid_y) {
                                dst_idx = idx;
                                break;
                            }
                        }
                    }
                    if (dst_idx != src_idx && dst_idx < drag_state->current_keys.size()) {
                        std::vector<std::string> next_order = drag_state->current_keys;
                        std::string moved = std::move(next_order[src_idx]);
                        next_order.erase(next_order.begin() + static_cast<ptrdiff_t>(src_idx));
                        next_order.insert(next_order.begin() + static_cast<ptrdiff_t>(dst_idx), std::move(moved));
                        state.perf_sidebar_order = std::move(next_order);
                        state.perf_sidebar_order_rev.set(state.perf_sidebar_order_rev.get() + 1);
                        *sidebar_widget_holder = build_sidebar_stack();
                        box_ptr->set_child_box((*sidebar_widget_holder)->create_render_node());
                    }
                };
                auto finish_drag = [&state, drag_state](ktui::PointerEvent&) {
                    if (drag_state->dragging) {
                        drag_state->dragging = false;
                        drag_state->active_key.clear();
                        state.perf_sidebar_order_rev.set(state.perf_sidebar_order_rev.get() + 1);
                        ktm::ui::save_ui_config(state);
                    } else {
                        drag_state->active_key.clear();
                    }
                };
                box.on_pointer_up = finish_drag;
                box.on_pointer_cancel = finish_drag;
            }
            if (!state.snapshot) return;
            const auto& p = state.snapshot->performance;
            std::string sig = build_sidebar_sig(p);
            if (sig != *last_dev_sig) {
                *last_dev_sig = std::move(sig);
                // Reset perf_selected to "cpu" if the currently selected device was hot-unplugged or hidden.
                const std::string cur_sel = state.perf_selected.get();
                bool valid_sel = (cur_sel == "cpu" || cur_sel == "mem" ||
                                  (cur_sel == "battery" && p.battery.present) ||
                                  (cur_sel == "bluetooth" && p.bluetooth.present));
                if (!valid_sel && cur_sel.rfind("disk:", 0) == 0) {
                    const size_t di = static_cast<size_t>(std::strtoul(cur_sel.c_str() + 5, nullptr, 10));
                    valid_sel = (di < p.disks.size());
                } else if (!valid_sel && cur_sel.rfind("net:", 0) == 0) {
                    const size_t ni = static_cast<size_t>(std::strtoul(cur_sel.c_str() + 4, nullptr, 10));
                    valid_sel = (ni < p.networks.size()) && is_net_visible(p.networks[ni]);
                } else if (!valid_sel && cur_sel.rfind("gpu:", 0) == 0) {
                    const size_t gi = static_cast<size_t>(std::strtoul(cur_sel.c_str() + 4, nullptr, 10));
                    valid_sel = (gi < p.gpus.size());
                } else if (!valid_sel && cur_sel.rfind("npu:", 0) == 0) {
                    const size_t ni = static_cast<size_t>(std::strtoul(cur_sel.c_str() + 4, nullptr, 10));
                    valid_sel = (ni < p.npus.size());
                }
                if (!valid_sel) {
                    state.perf_selected.set("cpu");
                }
                *sidebar_widget_holder = build_sidebar_stack();
                box.set_child_box((*sidebar_widget_holder)->create_render_node());
            }
        })
    }.reserve_scrollbar_space(true);

    auto make_chart_pointer_handler = [&state](std::string chart_id,
                                              std::function<void(ChartInspectState&)> populate_fn) {
        return [&state, cid = std::move(chart_id), pop = std::move(populate_fn)](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
            if (ev.button == ktui::PointerButton::Primary) {
                state.last_chart_pointer_ts = std::chrono::steady_clock::now();
                begin_or_update_chart_inspect(state, cid, ev.local_position, sz, pop, -1, true);
            }
        };
    };

    auto make_perf_canvas = [&state, &make_chart_pointer_handler](
        float height,
        std::function<void(ktui::PaintContext&, ktui::Vec2)> paint_fn,
        std::function<bool()> is_active_fn,
        const std::string& inspect_id,
        std::function<void(ChartInspectState&)> inspect_fn) -> ktui::Canvas {
        auto last_shift_bucket = std::make_shared<int>(-1);
        auto c = ktui::Canvas(std::move(paint_fn))
            .height(height)
            .corner_radius(0.0f)
            .border_width(0.0f)
            .background_color(ktui::Color::transparent())
            .border_color(ktui::Color::transparent())
            .bind(state.chart_scroll_phase, [is_active_fn, cid = inspect_id](ktui::RenderCanvas& rc, float phase) {
                if (is_active_fn && !is_active_fn()) return;
                // 仅当滚动位移跨过整数设备像素时才触发重绘，配合 GPU 整像素平移跳过绝大部分瓦片重算
                if (chart_scroll_phase_changed(cid.empty() ? nullptr : cid.c_str(), phase)) {
                    rc.mark_needs_paint();
                }
            })
            .bind(state.rev, [is_active_fn, last_shift_bucket, cid = inspect_id](ktui::RenderCanvas& rc, uint64_t) {
                *last_shift_bucket = -1;
                chart_scroll_track_reset(cid.empty() ? nullptr : cid.c_str());
                if (!is_active_fn || is_active_fn()) rc.mark_needs_paint();
            })
            .bind(state.perf_selected, [last_shift_bucket, cid = inspect_id](ktui::RenderCanvas& rc, const std::string&) {
                *last_shift_bucket = -1;
                chart_scroll_track_invalidate(cid.empty() ? nullptr : cid.c_str());
                rc.mark_needs_paint();
            })
            .bind(state.chart_inspect_rev, [last_shift_bucket](ktui::RenderCanvas& rc, uint64_t) {
                *last_shift_bucket = -1;
                rc.mark_needs_paint();
            });
        if (!inspect_id.empty() && inspect_fn) {
            c.on_pointer_down(make_chart_pointer_handler(inspect_id, inspect_fn));
            c.on_pointer_hover([&state, cid = inspect_id, pop = inspect_fn](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
                if (state.chart_inspect.active && state.chart_inspect.pinned) return;
                begin_or_update_chart_inspect(state, cid, ev.local_position, sz, pop, -1, false);
            });
            c.on_pointer_exit([&state, cid = inspect_id]() {
                if (state.chart_inspect.active && state.chart_inspect.chart_id == cid && !state.chart_inspect.pinned) {
                    clear_chart_inspect(state);
                }
            });
        }
        return c;
    };

    auto make_gpu_engine_chart = [&](size_t slot) -> ktui::WidgetPtr {
        const auto muted = ktui::ThemeContext::current().colors.text_secondary;
        auto slot_title = [&state, slot]() -> std::string {
            static constexpr const char* kFallbackNames[8] = {
                "3D", "Copy", "Overlay", "Video Decode", "Security", "Video Encode", "Video Processing", "VR"
            };
            if (const auto* g = current_gpu(state)) {
                if (const auto* eng = resolve_gpu_slot_engine(state, *g, slot)) {
                    return eng->name;
                }
            }
            return kFallbackNames[slot % 8];
        };
        auto slot_pct_text = [&state, slot]() -> std::string {
            if (const auto* g = current_gpu(state)) {
                if (const auto* eng = resolve_gpu_slot_engine(state, *g, slot)) {
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "%.0f%%", eng->utilization_percent);
                    return buf;
                }
            }
            return "0%";
        };
        return ktui::Expanded {
            ktui::ContextMenuArea {
                ktui::VStack {
                    ktui::HStack {
                        ktui::Text(slot_title())
                            .font_size(11.0f)
                            .color(muted)
                            .bind(state.perf_selected, [slot_title](ktui::RenderText& t, const std::string&) { t.set_text(slot_title()); })
                            .bind(state.gpu_slots_rev, [slot_title](ktui::RenderText& t, uint64_t) { t.set_text(slot_title()); })
                            .bind(state.rev, [slot_title](ktui::RenderText& t, uint64_t) { t.set_text(slot_title()); }),
                        ktui::Spacer(),
                        ktui::Text(slot_pct_text())
                            .font_size(11.0f)
                            .color(muted)
                            .tabular_nums(true)
                            .bind(state.perf_selected, [slot_pct_text](ktui::RenderText& t, const std::string&) { t.set_text(slot_pct_text()); })
                            .bind(state.gpu_slots_rev, [slot_pct_text](ktui::RenderText& t, uint64_t) { t.set_text(slot_pct_text()); })
                            .bind(state.rev, [slot_pct_text](ktui::RenderText& t, uint64_t) { t.set_text(slot_pct_text()); })
                    }.align_items(ktui::AlignItems::Center),
                    ktui::Expanded {
                        make_perf_canvas(
                            -1.0f,
                            [&state, slot](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_gpu_engine_chart(state, slot, ctx, sz); },
                            [&state]() { return is_gpu_or_npu_sel(state.perf_selected.get()) && state.gpu_view_mode.get() == 0; },
                            "perf:gpu_slot:" + std::to_string(slot),
                            [&state, slot](ChartInspectState& out) { populate_gpu_slot_inspect(state, slot, out); })
                        .bind(state.gpu_slots_rev, [cid = "perf:gpu_slot:" + std::to_string(slot)](ktui::RenderCanvas& c, uint64_t) {
                            chart_scroll_track_invalidate(cid.c_str());
                            c.mark_needs_paint();
                        })
                    }
                }
                .align_items(ktui::AlignItems::Stretch)
                .spacing(2.0f)
            }
            .items_builder([&state, slot]() -> std::vector<ktui::MenuFlyoutItem> {
                if (state.chart_inspect.active && state.chart_inspect.pinned) {
                    clear_chart_inspect(state);
                    return {};
                }
                if (state.chart_inspect.active) {
                    clear_chart_inspect(state);
                }
                std::vector<ktui::MenuFlyoutItem> items;
                const int vm = state.gpu_view_mode.get();
                if (const auto* g = current_gpu(state)) {
                    std::vector<ktui::MenuFlyoutItem> eng_items;
                    const auto* cur = resolve_gpu_slot_engine(state, *g, slot);
                    for (const auto& e : g->engines) {
                        std::string ename = e.name;
                        eng_items.push_back(
                            ktui::MenuFlyoutItem(ename)
                                .radio(true)
                                .checked(cur && cur->name == ename)
                                .on_click([&state, slot, ename]() {
                                    if (state.gpu_slot_engines.size() <= slot) {
                                        state.gpu_slot_engines.resize(slot + 1);
                                    }
                                    state.gpu_slot_engines[slot] = ename;
                                    state.gpu_slots_rev.set(state.gpu_slots_rev.get() + 1);
                                }));
                    }
                    if (!eng_items.empty()) {
                        items.push_back(ktui::MenuFlyoutItem(KTMT("Switch engine for this slot"))
                            .svg(menu_icons::kChip)
                            .sub_items(std::move(eng_items)));
                    }
                }
                items.push_back(ktui::MenuFlyoutItem(KTMT("View mode"))
                    .svg(menu_icons::kViewMode)
                    .sub_items({
                        ktui::MenuFlyoutItem(KTMT("Grid")).radio(true).checked(vm == 0).on_click([&state]() { state.gpu_view_mode.set(0); }),
                        ktui::MenuFlyoutItem(KTMT("Focus")).radio(true).checked(vm == 1).on_click([&state]() { state.gpu_view_mode.set(1); }),
                        ktui::MenuFlyoutItem(KTMT("List")).radio(true).checked(vm == 2).on_click([&state]() { state.gpu_view_mode.set(2); })
                    }));
                items.push_back(ktui::MenuFlyoutItem::separator());
                items.push_back(ktui::MenuFlyoutItem(KTMT("Open Resource Monitor"))
                    .svg(menu_icons::kMonitor)
                    .on_click([]() {
                        notify_status(KTMT("Open Resource Monitor"), ktm::SystemController::open_resource_monitor());
                    }));
                return items;
            })
        };
    };

    const auto muted_lbl = ktui::ThemeContext::current().colors.text_secondary;

    // Layer 1: Single Win11-style borderless-card Chart (CPU overall, Network, Battery)
    auto layer_single_chart = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(single_chart_top_left(state))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .bind(state.perf_selected, [&state](ktui::RenderText& t, const std::string&) {
                        t.set_text(single_chart_top_left(state));
                    }),
                ktui::Spacer(),
                ktui::Text(single_chart_top_right(state))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.perf_selected, [&state](ktui::RenderText& t, const std::string&) {
                        t.set_text(single_chart_top_right(state));
                    })
                    .bind(state.rev, [&state](ktui::RenderText& t, uint64_t) {
                        if (state.perf_selected.get().rfind("net:", 0) == 0) {
                            t.set_text(single_chart_top_right(state));
                        }
                    })
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                make_perf_canvas(
                    -1.0f,
                    [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_single_chart(state, ctx, sz); },
                    [&state]() { return is_single_chart_mode(state.perf_selected.get(), state.cpu_show_logical_cores.get()); },
                    "perf:single",
                    [&state](ChartInspectState& out) { populate_single_inspect(state, out); })
                .bind(state.cpu_show_kernel_times, [](ktui::RenderCanvas& c, bool) { c.mark_needs_paint(); })
            },
            make_time_axis_row(state, "perf:single")
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(3.0f)
    }
    .visible(true)
    .bind(state.perf_selected, [&state](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(is_single_chart_mode(sel, state.cpu_show_logical_cores.get()));
    })
    .bind(state.cpu_show_logical_cores, [&state](ktui::RenderVisibility& v, bool lc) {
        v.set_visible(is_single_chart_mode(state.perf_selected.get(), lc));
    });

    // Layer 2: CPU Logical Processors full grid — single zero-atlas GPU vector Canvas (1:1 Win11 Task Manager)
    auto layer_cpu_cores = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(std::string(KTMT("Utilization")) + " · " + time_span_label(state.chart_time_span_sec.get()))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .bind(state.chart_time_span_sec, [](ktui::RenderText& t, int sec) {
                        t.set_text(std::string(KTMT("Utilization")) + " · " + time_span_label(sec));
                    }),
                ktui::Spacer(),
                ktui::Text("100%").font_size(11.5f).color(muted_lbl).tabular_nums(true)
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                ktui::Canvas([&state](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                    paint_cpu_logical_grid(state, ctx, sz);
                })
                .height(-1.0f)
                .corner_radius(0.0f)
                .border_width(0.0f)
                .background_color(ktui::Color::transparent())
                .border_color(ktui::Color::transparent())
                .bind(state.chart_scroll_phase, [&state, last_bucket = std::make_shared<int>(-1)](ktui::RenderCanvas& c, float phase) {
                    if (state.perf_selected.get() == "cpu" && state.cpu_show_logical_cores.get()) {
                        const float cell_w = std::max(1.0f, c.size().x * 0.25f);
                        const float denom = std::max(1.0f, static_cast<float>(history_window_points(state) - 2));
                        const int bucket = static_cast<int>(std::lround(phase * (cell_w / denom) * 4.0f));
                        if (*last_bucket == bucket) return;
                        *last_bucket = bucket;
                        c.mark_needs_paint();
                    }
                })
                .bind(state.rev, [&state](ktui::RenderCanvas& c, uint64_t) {
                    if (state.perf_selected.get() == "cpu" && state.cpu_show_logical_cores.get()) {
                        c.mark_needs_paint();
                    }
                })
                .bind(state.cpu_show_kernel_times, [](ktui::RenderCanvas& c, bool) { c.mark_needs_paint(); })
                .bind(state.chart_inspect_rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
                .on_pointer_down([&state](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
                    if (ev.button == ktui::PointerButton::Primary) {
                        state.last_chart_pointer_ts = std::chrono::steady_clock::now();
                        handle_cpu_grid_inspect(state, ev, sz, true);
                    }
                })
                .on_pointer_hover([&state](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
                    if (state.chart_inspect.active && state.chart_inspect.pinned) return;
                    handle_cpu_grid_inspect(state, ev, sz, false);
                })
                .on_pointer_exit([&state]() {
                    if (state.chart_inspect.active && state.chart_inspect.chart_id == "perf:cpu_cores" &&
                        !state.chart_inspect.pinned) {
                        clear_chart_inspect(state);
                    }
                })
            }
        }
        .spacing(4.0f)
        .align_items(ktui::AlignItems::Stretch)
    }
    .visible(false)
    .bind(state.perf_selected, [&state](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel == "cpu" && state.cpu_show_logical_cores.get());
    })
    .bind(state.cpu_show_logical_cores, [&state](ktui::RenderVisibility& v, bool lc) {
        v.set_visible(state.perf_selected.get() == "cpu" && lc);
    });

    // Layer 3: Memory Win11-style Chart + Memory Composition Bar
    auto mem_total_label = [&state]() -> std::string {
        return state.snapshot ? fmt_bytes(state.snapshot->performance.memory.total_physical_bytes) : "100%";
    };
    auto layer_memory = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(KTMT("Memory usage")).font_size(11.5f).color(muted_lbl),
                ktui::Spacer(),
                ktui::Text(mem_total_label())
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.rev, [mem_total_label](ktui::RenderText& t, uint64_t) { t.set_text(mem_total_label()); })
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                make_perf_canvas(
                    -1.0f,
                    [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_mem_chart(state, ctx, sz); },
                    [&state]() { return state.perf_selected.get() == "mem"; },
                    "perf:mem",
                    [&state](ChartInspectState& out) { populate_mem_inspect(state, out); })
            },
            make_time_axis_row(state, "perf:mem"),
            make_perf_canvas(
                48.0f,
                [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_memory_composition_bar(state, ctx, sz); },
                [&state]() { return state.perf_selected.get() == "mem"; },
                "", nullptr)
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(4.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel == "mem");
    });

    // Layer 3b: Disk (Top: Active Time %, Bottom: Disk Transfer Rate Read/Write) — 1:1 with Win11 Task Manager
    auto layer_disk = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(KTMT("Active time")).font_size(11.5f).color(muted_lbl),
                ktui::Spacer(),
                ktui::Text("100%").font_size(11.5f).color(muted_lbl).tabular_nums(true)
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                make_perf_canvas(
                    -1.0f,
                    [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_disk_active_chart(state, ctx, sz); },
                    [&state]() { return state.perf_selected.get().rfind("disk:", 0) == 0; },
                    "perf:disk_active",
                    [&state](ChartInspectState& out) { populate_disk_active_inspect(state, out); })
            },
            make_time_axis_row(state, "perf:disk_active"),
            ktui::HStack {
                ktui::Text(KTMT("Disk transfer rate")).font_size(11.5f).color(muted_lbl),
                ktui::Spacer(),
                ktui::Text(disk_transfer_top_right(state))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.rev, [&state](ktui::RenderText& t, uint64_t) {
                        if (state.perf_selected.get().rfind("disk:", 0) == 0) {
                            t.set_text(disk_transfer_top_right(state));
                        }
                    })
                    .bind(state.perf_selected, [&state](ktui::RenderText& t, const std::string&) {
                        t.set_text(disk_transfer_top_right(state));
                    })
            }.align_items(ktui::AlignItems::Center),
            make_perf_canvas(
                82.0f,
                [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_disk_transfer_chart(state, ctx, sz); },
                [&state]() { return state.perf_selected.get().rfind("disk:", 0) == 0; },
                "perf:disk_xfer",
                [&state](ChartInspectState& out) { populate_disk_xfer_inspect(state, out); }),
            make_time_axis_row(state, "perf:disk_xfer")
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(3.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel.rfind("disk:", 0) == 0);
    });

    // Layer 4: GPU Multi-Engine (Win11 1:1 2x2 Grid by default / Focus / List) + Full-Width Stacked Dedicated & Shared Memory Charts
    auto gpu_engine_grid = ktui::Visibility {
        ktui::VStack {
            ktui::Expanded {
                ktui::HStack {
                    make_gpu_engine_chart(0),
                    make_gpu_engine_chart(1)
                }
                .align_items(ktui::AlignItems::Stretch)
                .spacing(6.0f)
            },
            ktui::Expanded {
                ktui::HStack {
                    make_gpu_engine_chart(2),
                    make_gpu_engine_chart(3)
                }
                .align_items(ktui::AlignItems::Stretch)
                .spacing(6.0f)
            }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(6.0f)
    }
    .visible(true)
    .bind(state.gpu_view_mode, [](ktui::RenderVisibility& v, int m) { v.set_visible(m == 0); });

    auto gpu_focus_title_fn = [&state]() -> std::string {
        const auto* g = current_gpu(state);
        if (!g) return "3D";
        std::string wanted = state.gpu_focus_engine.get();
        for (const auto& e : g->engines) {
            if (e.name == wanted) return e.name;
        }
        return !g->engines.empty() ? g->engines[0].name : "3D";
    };
    auto gpu_focus_pct_fn = [&state]() -> std::string {
        const auto* g = current_gpu(state);
        if (!g) return "0%";
        std::string wanted = state.gpu_focus_engine.get();
        const ktm::GpuEngineUsage* found = nullptr;
        for (const auto& e : g->engines) {
            if (e.name == wanted) { found = &e; break; }
        }
        if (!found && !g->engines.empty()) found = &g->engines[0];
        if (!found) return "0%";
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.0f%%", found->utilization_percent);
        return buf;
    };
    auto gpu_engine_focus = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(gpu_focus_title_fn())
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .bind(state.perf_selected, [gpu_focus_title_fn](ktui::RenderText& t, const std::string&) { t.set_text(gpu_focus_title_fn()); })
                    .bind(state.gpu_focus_engine, [gpu_focus_title_fn](ktui::RenderText& t, const std::string&) { t.set_text(gpu_focus_title_fn()); }),
                ktui::Spacer(),
                ktui::Text(gpu_focus_pct_fn())
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.perf_selected, [gpu_focus_pct_fn](ktui::RenderText& t, const std::string&) { t.set_text(gpu_focus_pct_fn()); })
                    .bind(state.gpu_focus_engine, [gpu_focus_pct_fn](ktui::RenderText& t, const std::string&) { t.set_text(gpu_focus_pct_fn()); })
                    .bind(state.rev, [gpu_focus_pct_fn](ktui::RenderText& t, uint64_t) { t.set_text(gpu_focus_pct_fn()); })
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                make_perf_canvas(
                    -1.0f,
                    [&state](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_gpu_focus_chart(state, ctx, sz); },
                    [&state]() { return is_gpu_or_npu_sel(state.perf_selected.get()) && state.gpu_view_mode.get() == 1; },
                    "perf:gpu_focus",
                    [&state](ChartInspectState& out) { populate_gpu_focus_inspect(state, out); })
                .bind(state.gpu_focus_engine, [](ktui::RenderCanvas& c, const std::string&) { c.mark_needs_paint(); })
            },
            make_time_axis_row(state, "perf:gpu_focus")
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(3.0f)
    }
    .visible(false)
    .bind(state.gpu_view_mode, [](ktui::RenderVisibility& v, int m) { v.set_visible(m == 1); });

    auto gpu_engine_list = ktui::Visibility {
        ktui::Canvas([&state](ktui::PaintContext& ctx, ktui::Vec2 sz) {
            paint_gpu_engine_list(state, ctx, sz);
        })
        .height(-1.0f)
        .corner_radius(0.0f)
        .border_width(0.0f)
        .background_color(ktui::Color::transparent())
        .border_color(ktui::Color::transparent())
        .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
    }
    .visible(false)
    .bind(state.gpu_view_mode, [](ktui::RenderVisibility& v, int m) { v.set_visible(m == 2); });

    auto gpu_vram_cap_label = [&state](bool dedicated) -> std::string {
        const auto* g = current_gpu(state);
        if (!g) return "100%";
        const uint64_t cap = dedicated ? g->dedicated_total_bytes : g->shared_total_bytes;
        return (cap > 0) ? fmt_bytes(cap) : "100%";
    };

    auto make_gpu_mem_block = [&](const char* title_key, bool dedicated, const char* inspect_id) {
        return ktui::VStack {
            ktui::HStack {
                ktui::Text(KTMT(title_key)).font_size(11.0f).color(muted_lbl),
                ktui::Spacer(),
                ktui::Text(gpu_vram_cap_label(dedicated))
                    .font_size(11.0f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.perf_selected, [gpu_vram_cap_label, dedicated](ktui::RenderText& t, const std::string&) { t.set_text(gpu_vram_cap_label(dedicated)); })
                    .bind(state.rev, [gpu_vram_cap_label, dedicated](ktui::RenderText& t, uint64_t) { t.set_text(gpu_vram_cap_label(dedicated)); })
            }.align_items(ktui::AlignItems::Center),
            make_perf_canvas(
                58.0f,
                [&state, dedicated](ktui::PaintContext& ctx, ktui::Vec2 sz) { paint_gpu_mem_single_chart(state, dedicated, ctx, sz); },
                [&state]() { return is_gpu_or_npu_sel(state.perf_selected.get()); },
                inspect_id,
                [&state, dedicated](ChartInspectState& out) { populate_gpu_mem_inspect(state, dedicated, out); })
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(2.0f);
    };
    auto layer_gpu = ktui::Visibility {
        ktui::VStack {
            ktui::Expanded {
                ktui::ZStack {
                    std::move(gpu_engine_grid),
                    std::move(gpu_engine_focus),
                    std::move(gpu_engine_list)
                }.fit(ktui::StackFit::Expand)
            },
            make_gpu_mem_block("Dedicated GPU memory", true, "perf:gpu_ded"),
            make_gpu_mem_block("Shared GPU memory", false, "perf:gpu_shared")
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(6.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(is_gpu_or_npu_sel(sel));
    });

    auto build_bt_sig = [](const ktm::BluetoothPerformance& bt) -> std::string {
        std::string sig = bt.present ? "1|" : "0|";
        for (const auto& d : bt.devices) {
            sig += d.address + ":" + d.name + ":" + (d.connected ? "1" : "0") + ":" + std::to_string(d.battery_percent) + ";";
        }
        return sig;
    };

    auto build_bt_device_list = [&state]() -> ktui::WidgetPtr {
        const auto& theme = ktui::ThemeContext::current();
        const ktui::Color muted = theme.colors.text_secondary;
        const ktui::Color accent = color_hex(perf_metric_color(kPerfColorBluetooth));
        const ktui::Color div_col = theme.is_dark
            ? ktui::Color{1.0f, 1.0f, 1.0f, 0.07f}
            : ktui::Color{0.0f, 0.0f, 0.0f, 0.07f};
        const ktui::Color dot_off = theme.is_dark
            ? ktui::Color{1.0f, 1.0f, 1.0f, 0.25f}
            : ktui::Color{0.0f, 0.0f, 0.0f, 0.25f};
        const ktui::Color bar_bg = theme.is_dark
            ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
            : ktui::Color{0.0f, 0.0f, 0.0f, 0.06f};
        const ktui::Color bar_border = theme.is_dark
            ? ktui::Color{1.0f, 1.0f, 1.0f, 0.16f}
            : ktui::Color{0.0f, 0.0f, 0.0f, 0.16f};

        std::vector<ktui::WidgetPtr> rows;
        if (!state.snapshot || !state.snapshot->performance.bluetooth.present) {
            rows.push_back(
                ktui::Box {
                    ktui::Text(KTMT("No Bluetooth adapter detected")).font_size(13.0f).color(muted)
                }.padding(12.0f, 14.0f));
        } else if (state.snapshot->performance.bluetooth.devices.empty()) {
            rows.push_back(
                ktui::Box {
                    ktui::Text(KTMT("No paired Bluetooth devices")).font_size(13.0f).color(muted)
                }.padding(12.0f, 14.0f));
        } else {
            const auto& devs = state.snapshot->performance.bluetooth.devices;
            for (size_t i = 0; i < devs.size(); ++i) {
                const auto d = devs[i];
                if (i > 0) {
                    rows.push_back(ktui::Box().height(1.0f).background_color(div_col));
                }
                std::string sub = KTMT(d.category.c_str());
                if (d.is_ble && d.category != "BLE") sub += " (BLE)";
                if (!d.address.empty()) sub += "  |  " + d.address;

                std::vector<ktui::WidgetPtr> row_parts;
                row_parts.push_back(
                    ktui::Box()
                        .width(8.0f)
                        .height(8.0f)
                        .corner_radius(4.0f)
                        .background_color(d.connected ? accent : dot_off));
                row_parts.push_back(
                    ktui::Expanded {
                        ktui::VStack {
                            ktui::Text(d.name)
                                .font_size(13.0f)
                                .font_weight(ktui::FontWeight::SemiBold)
                                .overflow(ktui::TextOverflow::Ellipsis),
                            ktui::Text(sub)
                                .font_size(11.5f)
                                .tabular_nums(true)
                                .color(muted)
                                .overflow(ktui::TextOverflow::Ellipsis)
                        }
                        .align_items(ktui::AlignItems::Stretch)
                        .spacing(2.0f)
                    });
                if (d.battery_percent >= 0) {
                    const int pct = d.battery_percent;
                    row_parts.push_back(
                        ktui::Canvas([pct, bar_bg, bar_border](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                            ctx.draw_rect(ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y), bar_bg, 2.0f, 0.0f);
                            ctx.draw_rect(ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y), bar_border, 2.0f, 1.0f);
                            const float fw = std::clamp(static_cast<float>(pct) / 100.0f, 0.0f, 1.0f) * (sz.x - 4.0f);
                            if (fw > 0.5f) {
                                ctx.draw_rect(ktui::Rect::from_xywh(2.0f, 2.0f, fw, sz.y - 4.0f),
                                              pct <= 20 ? color_hex(0xE81123) : color_hex(perf_metric_color(kPerfColorBattery)), 1.0f, 0.0f);
                            }
                        })
                        .width(24.0f)
                        .height(11.0f)
                        .corner_radius(0.0f)
                        .border_width(0.0f)
                        .background_color(ktui::Color::transparent())
                        .border_color(ktui::Color::transparent()));
                    row_parts.push_back(
                        ktui::Text(std::to_string(pct) + "%")
                            .font_size(12.0f)
                            .tabular_nums(true));
                }
                row_parts.push_back(
                    ktui::Text(d.connected ? KTMT("Connected") : KTMT("Disconnected"))
                        .font_size(12.0f)
                        .color(d.connected ? accent : muted));

                rows.push_back(
                    ktui::ContextMenuArea {
                        ktui::Box {
                            ktui::HStack(std::move(row_parts))
                                .align_items(ktui::AlignItems::Center)
                                .spacing(10.0f)
                        }
                        .padding(8.0f, 14.0f)
                        .corner_radius(4.0f)
                        .pointer_reveal(true)
                        .background_color(ktui::Color::transparent())
                    }
                    .items_builder([addr = d.address, name = d.name]() -> std::vector<ktui::MenuFlyoutItem> {
                        std::vector<ktui::MenuFlyoutItem> mitems;
                        if (!addr.empty()) {
                            mitems.push_back(ktui::MenuFlyoutItem(KTMT("Copy MAC address"))
                                .svg(menu_icons::kCopy)
                                .on_click([addr]() { copy_text_to_clipboard(addr); }));
                        }
                        mitems.push_back(ktui::MenuFlyoutItem(KTMT("Copy device name"))
                            .svg(menu_icons::kCopy)
                            .on_click([name]() { copy_text_to_clipboard(name); }));
                        if (!addr.empty()) {
                            mitems.push_back(ktui::MenuFlyoutItem::separator());
                            mitems.push_back(ktui::MenuFlyoutItem(KTMT("Remove device"))
                                .on_click([addr, name]() {
                                    notify_status(std::string(KTMT("Remove device")) + ": " + name,
                                                  ktm::SystemController::remove_bluetooth_device(addr));
                                }));
                        }
                        mitems.push_back(ktui::MenuFlyoutItem::separator());
                        mitems.push_back(ktui::MenuFlyoutItem(KTMT("Open Bluetooth settings"))
                            .svg(menu_icons::kMonitor)
                            .on_click([]() {
                                ktm::platform::open_system_uri("ms-settings:bluetooth");
                            }));
                        return mitems;
                    }));
            }
        }
        return ktui::VStack(std::move(rows))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(0.0f);
    };

    auto last_bt_sig = std::make_shared<std::string>(
        state.snapshot ? build_bt_sig(state.snapshot->performance.bluetooth) : "");
    auto bt_list_holder = std::make_shared<ktui::WidgetPtr>();
    const auto& bt_theme = ktui::ThemeContext::current();
    const ktui::Color bt_border = bt_theme.is_dark
        ? ktui::Color{1.0f, 1.0f, 1.0f, 0.14f}
        : ktui::Color{0.0f, 0.0f, 0.0f, 0.14f};
    const ktui::Color bt_bg = bt_theme.is_dark
        ? ktui::Color{1.0f, 1.0f, 1.0f, 0.025f}
        : ktui::Color{0.0f, 0.0f, 0.0f, 0.018f};

    auto layer_bluetooth = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(KTMT("Paired & connected devices"))
                    .font_size(12.0f)
                    .color(ktui::ThemeContext::current().colors.text_secondary),
                ktui::Spacer(),
                ktui::Text("")
                    .font_size(12.0f)
                    .tabular_nums(true)
                    .color(ktui::ThemeContext::current().colors.text_secondary)
                    .bind(state.rev, [&state](ktui::RenderText& t, uint64_t) {
                        if (!state.snapshot) return;
                        const auto& bt = state.snapshot->performance.bluetooth;
                        t.set_text(std::to_string(bt.connected_count) + " / " + std::to_string(bt.paired_count));
                    })
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                ktui::Box {
                    ktui::ScrollView {
                        ktui::Box {
                            build_bt_device_list()
                        }
                        .padding(4.0f, 4.0f)
                        .bind(state.rev, [&state, build_bt_sig, build_bt_device_list, last_bt_sig, bt_list_holder](ktui::RenderDecoratedBox& box, uint64_t) {
                            if (!state.snapshot || state.perf_selected.get() != "bluetooth") return;
                            std::string sig = build_bt_sig(state.snapshot->performance.bluetooth);
                            if (sig != *last_bt_sig) {
                                *last_bt_sig = std::move(sig);
                                *bt_list_holder = build_bt_device_list();
                                box.set_child_box((*bt_list_holder)->create_render_node());
                            }
                        })
                    }.reserve_scrollbar_space(true)
                }
                .corner_radius(4.0f)
                .border_width(1.0f)
                .border_color(bt_border)
                .background_color(bt_bg)
            }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(4.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel == "bluetooth");
    });

    // Right pane fills 100% height: Header on top, Expanded chart area in middle, Stats anchored at bottom!
    auto right_pane = ktui::ContextMenuArea {
        ktui::Box {
            ktui::VStack {
                ktui::HStack {
                    ktui::Text("CPU")
                        .font_size(24.0f)
                        .font_weight(ktui::FontWeight::SemiBold)
                        .bind(state.perf_selected, [&state](ktui::RenderText& t, const std::string&) {
                            t.set_text(build_perf_header_title(state));
                        }),
                    ktui::Spacer(),
                    ktui::Text("")
                        .font_size(14.0f)
                        .color(ktui::ThemeContext::current().colors.text_secondary)
                        .bind(state.perf_selected, [&state](ktui::RenderText& t, const std::string&) {
                            t.set_text(build_perf_header_model(state));
                        })
                        .bind(state.rev, [&state](ktui::RenderText& t, uint64_t) {
                            t.set_text(build_perf_header_model(state));
                        })
                }.align_items(ktui::AlignItems::Center),

                ktui::Expanded {
                    ktui::Box {
                        ktui::ZStack {
                            std::move(layer_single_chart),
                            std::move(layer_cpu_cores),
                            std::move(layer_memory),
                            std::move(layer_disk),
                            std::move(layer_gpu),
                            std::move(layer_bluetooth)
                        }.fit(ktui::StackFit::Expand)
                    }
                    .background_color(ktui::Color::transparent())
                    .on_click([&state]() {
                        const auto now = std::chrono::steady_clock::now();
                        const auto chart_dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - state.last_chart_pointer_ts).count();
                        if (chart_dt >= 0 && chart_dt <= 80) {
                            return;
                        }
                        if (state.chart_inspect.active) {
                            clear_chart_inspect(state);
                        }
                    })
                },

                ktui::Canvas([&state](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                    paint_win11_stats_panel(state, ctx, sz);
                })
                .height(200.0f)
                .corner_radius(0.0f)
                .border_width(0.0f)
                .background_color(ktui::Color::transparent())
                .border_color(ktui::Color::transparent())
                .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
                .bind(state.perf_selected, [](ktui::RenderCanvas& c, const std::string&) { c.mark_needs_paint(); })
            }
            .align_items(ktui::AlignItems::Stretch)
            .spacing(10.0f)
        }.padding(10.0f, 18.0f)
        .on_click([&state]() {
            const auto now = std::chrono::steady_clock::now();
            const auto chart_dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - state.last_chart_pointer_ts).count();
            if (chart_dt >= 0 && chart_dt <= 80) return;
            if (state.chart_inspect.active) {
                clear_chart_inspect(state);
            }
        })
    }
    .items_builder([&state]() -> std::vector<ktui::MenuFlyoutItem> {
        if (state.chart_inspect.active && state.chart_inspect.pinned) {
            clear_chart_inspect(state);
            return {};
        }
        if (state.chart_inspect.active) {
            clear_chart_inspect(state);
        }
        std::vector<ktui::MenuFlyoutItem> items;
        const std::string sel = state.perf_selected.get();

        auto copy_perf_summary = [&state]() {
            if (!state.snapshot) return;
            const auto& perf = state.snapshot->performance;
            const std::string cur_sel = state.perf_selected.get();
            std::string text = build_perf_header_title(state) + "\r\n\t" + build_perf_header_model(state) + "\r\n";
            char b[256]{};
            if (cur_sel == "cpu") {
                std::snprintf(b, sizeof(b), KTMT("\tUtilization:\t%.0f%%\r\n\tSpeed:\t%.2f GHz\r\n\tCores:\t%u\r\n\tLogical processors:\t%u\r\n\tUp time:\t%s\r\n"),
                              perf.cpu.total_utilization, perf.cpu.current_speed_ghz,
                              perf.cpu.physical_cores, perf.cpu.logical_processors,
                              fmt_uptime(perf.cpu.uptime_seconds).c_str());
                text += b;
            } else if (cur_sel == "mem") {
                text += std::string(KTMT("\tIn use:\t")) + fmt_bytes(perf.memory.in_use_bytes) + KTMT("\r\n\tAvailable:\t") + fmt_bytes(perf.memory.available_bytes) + "\r\n";
            } else if (cur_sel == "bluetooth") {
                const auto& bt = perf.bluetooth;
                text += std::string("\t") + KTMT("Bluetooth address:") + "\t" + bt.radio_address + "\r\n";
                text += std::string("\t") + KTMT("Manufacturer:") + "\t" + bt.manufacturer + "\r\n";
                text += std::string("\t") + KTMT("Connected") + ":\t" + std::to_string(bt.connected_count) + " / " + std::to_string(bt.paired_count) + "\r\n";
                for (const auto& d : bt.devices) {
                    text += "\t- " + d.name + " (" + d.address + ", " + (d.connected ? KTMT("Connected") : KTMT("Disconnected"));
                    if (d.battery_percent >= 0) text += ", " + std::to_string(d.battery_percent) + "%";
                    text += ")\r\n";
                }
            } else if (const auto* g = current_gpu(state)) {
                std::snprintf(b, sizeof(b), KTMT("\tUtilization:\t%.0f%%\r\n\tTemperature:\t%.0f °C\r\n\tPower:\t%.1f W\r\n\tCore clock:\t%u MHz\r\n\tMemory clock:\t%u MHz\r\n"),
                              g->overall_utilization, g->temperature_c, g->power_watts,
                              g->core_clock_mhz, g->mem_clock_mhz);
                text += b;
            }
            copy_text_to_clipboard(text);
        };

        if (sel == "cpu") {
            const bool lc = state.cpu_show_logical_cores.get();
            const bool kt = state.cpu_show_kernel_times.get();
            items.push_back(ktui::MenuFlyoutItem(KTMT("Change graph to"))
                .svg(menu_icons::kChart)
                .sub_items({
                    ktui::MenuFlyoutItem(KTMT("Overall utilization")).radio(true).checked(!lc).on_click([&state]() { state.cpu_show_logical_cores.set(false); }),
                    ktui::MenuFlyoutItem(KTMT("Logical processors")).radio(true).checked(lc).on_click([&state]() { state.cpu_show_logical_cores.set(true); })
                }));
            items.push_back(
                ktui::MenuFlyoutItem(KTMT("Show kernel time"))
                    .is_checkable(true)
                    .checked(kt)
                    .on_click([&state, kt]() {
                        state.cpu_show_kernel_times.set(!kt);
                    }));
            items.push_back(ktui::MenuFlyoutItem::separator());
        } else if (const auto* g = current_gpu(state)) {
            const int vm = state.gpu_view_mode.get();
            items.push_back(ktui::MenuFlyoutItem(KTMT("View mode"))
                .svg(menu_icons::kViewMode)
                .sub_items({
                    ktui::MenuFlyoutItem(KTMT("Grid")).radio(true).checked(vm == 0).on_click([&state]() { state.gpu_view_mode.set(0); }),
                    ktui::MenuFlyoutItem(KTMT("Focus")).radio(true).checked(vm == 1).on_click([&state]() { state.gpu_view_mode.set(1); }),
                    ktui::MenuFlyoutItem(KTMT("List")).radio(true).checked(vm == 2).on_click([&state]() { state.gpu_view_mode.set(2); })
                }));
            if (!g->engines.empty()) {
                std::vector<ktui::MenuFlyoutItem> focus_items;
                std::string cur_focus = state.gpu_focus_engine.get();
                for (const auto& e : g->engines) {
                    std::string ename = e.name;
                    focus_items.push_back(
                        ktui::MenuFlyoutItem(ename)
                            .radio(true)
                            .checked(cur_focus == ename)
                            .on_click([&state, ename]() {
                                state.gpu_focus_engine.set(ename);
                                state.gpu_view_mode.set(1);
                            }));
                }
                items.push_back(ktui::MenuFlyoutItem(KTMT("Focus engine"))
                    .svg(menu_icons::kChip)
                    .sub_items(std::move(focus_items)));
            }
            items.push_back(ktui::MenuFlyoutItem::separator());
        }

        if (sel == "battery") {
            auto plans = ktm::SystemController::list_power_plans();
            if (!plans.empty()) {
                std::vector<ktui::MenuFlyoutItem> plan_items;
                plan_items.reserve(plans.size());
                for (const auto& plan : plans) {
                    std::string guid = plan.guid;
                    std::string name = plan.name;
                    plan_items.push_back(
                        ktui::MenuFlyoutItem(name)
                            .radio(true)
                            .checked(plan.active)
                            .on_click([guid, name]() {
                                notify_status(
                                    std::string(KTMT("Power plan")) + ": " + name,
                                    ktm::SystemController::set_active_power_plan(guid));
                            }));
                }
                items.push_back(ktui::MenuFlyoutItem(KTMT("Power plan")).sub_items(std::move(plan_items)));
                items.push_back(ktui::MenuFlyoutItem::separator());
            }
        }
        if (sel == "bluetooth") {
            items.push_back(ktui::MenuFlyoutItem(KTMT("Open Bluetooth settings"))
                .svg(menu_icons::kMonitor)
                .on_click([]() {
                    ktm::platform::open_system_uri("ms-settings:bluetooth");
                }));
            items.push_back(ktui::MenuFlyoutItem::separator());
        }
        items.push_back(make_update_speed_submenu(state));
        items.push_back(make_time_span_submenu(state, state.chart_time_span_sec, 900));
        items.push_back(ktui::MenuFlyoutItem::separator());
        items.push_back(ktui::MenuFlyoutItem(KTMT("Copy summary"))
            .svg(menu_icons::kCopy)
            .on_click(copy_perf_summary));
        items.push_back(ktui::MenuFlyoutItem(KTMT("Open Resource Monitor"))
            .svg(menu_icons::kMonitor)
            .on_click([]() {
                notify_status(KTMT("Open Resource Monitor"), ktm::SystemController::open_resource_monitor());
            }));
        return items;
    });

    static constexpr float kLeftMinW = 160.0f;
    static constexpr float kLeftMaxW = 480.0f;
    static constexpr float kRightMinW = 480.0f;
    static constexpr float kRightMinH = 500.0f;
    static constexpr float kSplitterW = 6.0f;

    const float default_left_w = (density == 0) ? 232.0f : ((density == 2) ? 266.0f : 248.0f);
    auto resolve_left_w = [default_left_w](float saved_w) -> float {
        return (saved_w >= kLeftMinW && saved_w <= kLeftMaxW) ? saved_w : default_left_w;
    };
    const float init_left_w = resolve_left_w(state.perf_sidebar_width.get());

    // 可拖拽左右分栏拖动条 (支持 ResizeEW 光标、悬停/拖拽高亮指示、双击恢复默认宽度)
    class RenderPerfSplitter final : public ktui::RenderBox {
    public:
        RenderPerfSplitter(UiAppState& st, float def_w)
            : m_state(st), m_default_w(def_w) {
            cursor_shape = ktui::CursorShape::ResizeEW;
            on_pointer_enter = [this](ktui::PointerEvent&) {
                m_hovered = true;
                mark_needs_paint();
            };
            on_pointer_exit = [this](ktui::PointerEvent&) {
                m_hovered = false;
                mark_needs_paint();
            };
            on_pointer_down = [this](ktui::PointerEvent& ev) {
                if (ev.button != ktui::PointerButton::Primary) return;
                const auto now = std::chrono::steady_clock::now();
                const auto dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_last_down_ts).count();
                m_last_down_ts = now;
                if (dt > 0 && dt <= 350) {
                    m_dragging = false;
                    chart_scroll_tracks_clear();
                    m_state.perf_sidebar_width.set(0.0f);
                    ktm::ui::save_ui_config(m_state);
                    mark_needs_paint();
                    return;
                }
                const float cur_saved = m_state.perf_sidebar_width.get();
                m_drag_start_w = (cur_saved >= kLeftMinW && cur_saved <= kLeftMaxW) ? cur_saved : m_default_w;
                m_drag_start_x = ev.position.x;
                m_dragging = true;
                mark_needs_paint();
            };
            on_pointer_move = [this](ktui::PointerEvent& ev) {
                if (!m_dragging) return;
                float max_w = kLeftMaxW;
                if (auto* p = parent(); p && p->as_render_box()) {
                    const float total_w = p->as_render_box()->size().x;
                    if (total_w > kLeftMinW + 180.0f) {
                        max_w = std::min(kLeftMaxW, std::max(kLeftMinW, total_w - 220.0f));
                    }
                }
                const float next_w = std::clamp(
                    std::round(m_drag_start_w + (ev.position.x - m_drag_start_x)),
                    kLeftMinW, max_w);
                if (std::abs(m_state.perf_sidebar_width.get() - next_w) >= 0.5f) {
                    chart_scroll_tracks_clear();
                    m_state.perf_sidebar_width.set(next_w);
                }
            };
            auto end_drag = [this](ktui::PointerEvent&) {
                if (!m_dragging) return;
                m_dragging = false;
                mark_needs_paint();
                ktm::ui::save_ui_config(m_state);
            };
            on_pointer_up = end_drag;
            on_pointer_cancel = end_drag;
        }

        ktui::InputMessageResult handle_input_message(const ktui::InputMessage& msg) override {
            if (msg.kind == ktui::InputMessageKind::Pointer) {
                return route_pointer_input(msg);
            }
            return ktui::InputMessageResult::Ignored;
        }

        void perform_layout() override {
            const float h = std::isfinite(m_constraints.max_height) ? m_constraints.max_height : m_constraints.min_height;
            set_size(m_constraints.constrain(ktui::Vec2{kSplitterW, h}));
        }

        void paint(ktui::PaintContext& ctx) override {
            const ktui::Vec2 sz = size();
            const float cx = std::floor(sz.x * 0.5f);
            const auto& theme = ktui::ThemeContext::current();
            if (m_dragging || m_hovered) {
                ktui::Color accent = theme.colors.primary;
                accent.a = m_dragging ? 0.85f : 0.50f;
                ctx.draw_rect(ktui::Rect::from_xywh(cx - 1.0f, 0.0f, 2.0f, sz.y), accent, 0.0f, 0.0f);
                const float pill_h = std::min(28.0f, std::max(12.0f, sz.y * 0.12f));
                ktui::Color pill = theme.colors.primary;
                pill.a = m_dragging ? 1.0f : 0.80f;
                ctx.draw_rect(ktui::Rect::from_xywh(cx - 1.5f, (sz.y - pill_h) * 0.5f, 3.0f, pill_h), pill, 1.5f, 0.0f);
            } else {
                ctx.draw_rect(ktui::Rect::from_xywh(cx, 0.0f, 1.0f, sz.y),
                              ktui::Color{0.5f, 0.5f, 0.5f, 0.14f}, 0.0f, 0.0f);
            }
        }

    private:
        UiAppState& m_state;
        float m_default_w{248.0f};
        bool m_hovered{false};
        bool m_dragging{false};
        float m_drag_start_x{0.0f};
        float m_drag_start_w{248.0f};
        std::chrono::steady_clock::time_point m_last_down_ts{};
    };

    class PerfSplitterWidget final : public ktui::Widget {
    public:
        PerfSplitterWidget(UiAppState& st, float def_w) : m_state(st), m_default_w(def_w) {}
        std::shared_ptr<ktui::RenderBox> create_render_node() override {
            auto node = std::make_shared<RenderPerfSplitter>(m_state, m_default_w);
            apply_bindings(node);
            return node;
        }
        void update_render_node(std::shared_ptr<ktui::RenderBox> node) override {
            apply_bindings(std::move(node));
        }
    private:
        UiAppState& m_state;
        float m_default_w{248.0f};
    };

    // 右侧详情区视口适配滚动容器：视口足够大时 100% 铺满（无滚动条），低于最小宽高时保持最小尺寸并启用纵/横向滚动
    class RenderPerfScrollHost final : public ktui::RenderBox {
    public:
        RenderPerfScrollHost(float min_w, float min_h, std::shared_ptr<ktui::RenderBox> inner_child)
            : m_min_w(min_w), m_min_h(min_h) {
            m_content_box = std::make_shared<ktui::RenderDecoratedBox>();
            m_content_box->set_child_box(std::move(inner_child));

            m_scroll_view = std::make_shared<ktui::RenderScrollView>();
            m_scroll_view->set_horizontal_scroll(true);
            m_scroll_view->set_scrollbar_layout_mode(ktui::ScrollBarLayoutMode::ReserveSpace);
            m_scroll_view->set_edge_feather(false, 0.0f);
            m_scroll_view->set_on_scroll([](float, float) {
                chart_scroll_tracks_clear();
            });
            m_scroll_view->set_child_box(m_content_box);
            append_child(m_scroll_view.get());
        }

        ktui::InputMessageResult handle_input_message(const ktui::InputMessage& msg) override {
            return m_scroll_view ? m_scroll_view->handle_input_message(msg) : ktui::InputMessageResult::Ignored;
        }

        void perform_layout() override {
            const float vp_w = std::isfinite(m_constraints.max_width) ? m_constraints.max_width : m_min_w;
            const float vp_h = std::isfinite(m_constraints.max_height) ? m_constraints.max_height : m_min_h;
            constexpr float kGutter = ktui::WinUIScrollBar::kTrackWidth + ktui::WinUIScrollBar::kRightMargin + 2.0f;
            bool need_v = (m_min_h > vp_h + 0.5f);
            bool need_h = (m_min_w > vp_w + 0.5f);
            if (need_v && !need_h && (m_min_w > std::max(0.0f, vp_w - kGutter) + 0.5f)) need_h = true;
            if (need_h && !need_v && (m_min_h > std::max(0.0f, vp_h - kGutter) + 0.5f)) need_v = true;
            const float avail_w = std::max(0.0f, vp_w - (need_v ? kGutter : 0.0f));
            const float avail_h = std::max(0.0f, vp_h - (need_h ? kGutter : 0.0f));
            const float content_w = std::max(m_min_w, avail_w);
            const float content_h = std::max(m_min_h, avail_h);
            if (m_content_box) {
                m_content_box->set_width(content_w);
                m_content_box->set_height(content_h);
            }
            if (m_scroll_view) {
                m_scroll_view->layout(ktui::BoxConstraints::tight(ktui::Vec2{vp_w, vp_h}), true);
                m_scroll_view->set_offset(ktui::Vec2{0.0f, 0.0f});
            }
            set_size(ktui::Vec2{vp_w, vp_h});
        }

        void paint(ktui::PaintContext& ctx) override {
            if (m_scroll_view) {
                m_scroll_view->paint(ctx);
            }
        }

        bool hit_test(ktui::HitTestResult& result, ktui::PointF local_position) override {
            if (!m_scroll_view) return false;
            return m_scroll_view->hit_test(result, local_position);
        }

        bool hit_test_touch(ktui::HitTestResult& result, ktui::PointF local_position) override {
            if (!m_scroll_view) return false;
            return m_scroll_view->hit_test_touch(result, local_position);
        }

    private:
        float m_min_w{480.0f};
        float m_min_h{500.0f};
        std::shared_ptr<ktui::RenderDecoratedBox> m_content_box;
        std::shared_ptr<ktui::RenderScrollView> m_scroll_view;
    };

    class PerfScrollHostWidget final : public ktui::Widget {
    public:
        PerfScrollHostWidget(float min_w, float min_h, ktui::WidgetPtr child)
            : m_min_w(min_w), m_min_h(min_h), m_child(std::move(child)) {}
        std::shared_ptr<ktui::RenderBox> create_render_node() override {
            std::shared_ptr<ktui::RenderBox> inner;
            if (m_child) {
                inner = m_child->create_render_node();
                m_child->set_render_node(inner);
            }
            auto node = std::make_shared<RenderPerfScrollHost>(m_min_w, m_min_h, std::move(inner));
            apply_bindings(node);
            return node;
        }
        void update_render_node(std::shared_ptr<ktui::RenderBox> node) override {
            apply_bindings(std::move(node));
        }
    private:
        float m_min_w{480.0f};
        float m_min_h{500.0f};
        ktui::WidgetPtr m_child;
    };

    ktui::WidgetPtr splitter_widget = std::make_shared<PerfSplitterWidget>(state, default_left_w);
    ktui::WidgetPtr right_scroll_widget = std::make_shared<PerfScrollHostWidget>(
        kRightMinW, kRightMinH, ktui::WidgetPtr(std::move(right_pane)));

    // Keep all widgets inside one permanent KTUI widget tree (never orphan BindingGroups!)
    return ktui::HStack {
        ktui::Box { std::move(left_pane) }
            .width(init_left_w)
            .bind(state.perf_sidebar_width, [resolve_left_w](ktui::RenderDecoratedBox& b, float w) {
                b.set_width(resolve_left_w(w));
            }),

        std::move(splitter_widget),

        ktui::Expanded { std::move(right_scroll_widget) }
    }
    .spacing(0.0f)
    .align_items(ktui::AlignItems::Stretch);
}

} // namespace ktm::ui
