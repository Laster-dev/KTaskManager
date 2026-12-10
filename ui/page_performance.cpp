#include "ui_state.hpp"
#include "context_menu_kit.hpp"

#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

namespace ktm::ui {

namespace {

ktui::Color color_hex(uint32_t rgb, float a = 1.0f) noexcept {
    return ktui::Color{
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        a
    };
}

constexpr uint32_t kCpuColor     = 0x117DBB;
constexpr uint32_t kMemColor     = 0x8B12AE;
constexpr uint32_t kDiskColor    = 0x4D9A06;
constexpr uint32_t kNetColor     = 0xA74F01;
constexpr uint32_t kGpuColor     = 0x9B4DCA;
constexpr uint32_t kBatteryColor = 0x52B748;

float compute_stream_phase(const UiAppState& state) noexcept {
    const int sp = state.update_speed_idx.get();
    if (sp == 3) return 0.0f; // Paused
    const float interval = (sp == 0) ? 0.5f : ((sp == 2) ? 2.0f : 1.0f);
    const auto now = std::chrono::steady_clock::now();
    const float elapsed = std::chrono::duration<float>(now - state.last_sample_time).count();
    return std::clamp(elapsed / interval, 0.0f, 0.999f);
}

std::vector<float> pad_history_60(const ktm::RingBuffer<float, 60>& rb) {
    auto vals = rb.to_vector();
    for (float& v : vals) {
        if (!std::isfinite(v) || v < 0.0f) v = 0.0f;
        else if (v > 1e9f) v = 1e9f;
    }
    if (vals.size() < 60) {
        std::vector<float> padded(60 - vals.size(), 0.0f);
        padded.insert(padded.end(), vals.begin(), vals.end());
        return padded;
    }
    return vals;
}

// Sharp 0px-radius waveform box (used for sidebar 56x40 mini-graphs and CPU logical-processor grid)
void draw_sharp_waveform(
    ktui::PaintContext& ctx,
    ktui::Rect box,
    const std::vector<float>& vals,
    float max_val,
    uint32_t accent_rgb,
    bool is_dark,
    bool draw_grid,
    const std::vector<float>* kernel_vals = nullptr) {
    if (box.width() < 8.0f || box.height() < 8.0f) return;
    if (max_val <= 0.0001f) max_val = 100.0f;

    const ktui::Color bg = is_dark ? ktui::Color{0.085f, 0.09f, 0.10f, 0.90f}
                                   : ktui::Color{1.0f, 1.0f, 1.0f, 0.95f};
    const ktui::Color grid_c = is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.055f}
                                       : ktui::Color{0.0f, 0.0f, 0.0f, 0.06f};
    const ktui::Color border_c = color_hex(accent_rgb, is_dark ? 0.65f : 0.75f);
    const ktui::Color fill_c = color_hex(accent_rgb, is_dark ? 0.22f : 0.16f);
    const ktui::Color line_c = color_hex(accent_rgb, 0.95f);

    ctx.draw_rect(box, bg, 0.0f, 0.0f);

    if (draw_grid) {
        constexpr int kCols = 6;
        constexpr int kRows = 5;
        for (int i = 1; i < kCols; ++i) {
            float gx = box.min_x + box.width() * (static_cast<float>(i) / static_cast<float>(kCols));
            ctx.draw_line(ktui::PointF{gx, box.min_y}, ktui::PointF{gx, box.max_y}, grid_c, 1.0f);
        }
        for (int j = 1; j < kRows; ++j) {
            float gy = box.min_y + box.height() * (static_cast<float>(j) / static_cast<float>(kRows));
            ctx.draw_line(ktui::PointF{box.min_x, gy}, ktui::PointF{box.max_x, gy}, grid_c, 1.0f);
        }
    }

    const size_t n = vals.size();
    if (n >= 2) {
        const float dx = box.width() / static_cast<float>(n - 1);
        auto pt_at = [&](size_t i) -> ktui::PointF {
            float v = std::clamp(vals[i] / max_val, 0.0f, 1.0f);
            return ktui::PointF{
                box.min_x + static_cast<float>(i) * dx,
                box.max_y - v * (box.height() - 2.0f) - 1.0f
            };
        };
        for (size_t i = 0; i + 1 < n; ++i) {
            ktui::PointF p0 = pt_at(i);
            ktui::PointF p1 = pt_at(i + 1);
            float mid_y = (p0.y + p1.y) * 0.5f;
            float fh = std::max(0.0f, box.max_y - mid_y);
            if (fh > 0.5f) {
                ctx.draw_rect(ktui::Rect::from_xywh(p0.x, mid_y, std::max(1.0f, dx + 0.5f), fh), fill_c, 0.0f, 0.0f);
            }
        }
        for (size_t i = 0; i + 1 < n; ++i) {
            ctx.draw_line(pt_at(i), pt_at(i + 1), line_c, 1.15f);
        }
    }

    if (kernel_vals && kernel_vals->size() >= 2) {
        const size_t kn = kernel_vals->size();
        const float kdx = box.width() / static_cast<float>(kn - 1);
        const ktui::Color k_fill = color_hex(0xD83B01, is_dark ? 0.24f : 0.18f);
        const ktui::Color k_line = color_hex(0xD83B01, 0.90f);
        auto kpt = [&](size_t i) -> ktui::PointF {
            float v = std::clamp((*kernel_vals)[i] / max_val, 0.0f, 1.0f);
            return ktui::PointF{
                box.min_x + static_cast<float>(i) * kdx,
                box.max_y - v * (box.height() - 2.0f) - 1.0f
            };
        };
        for (size_t i = 0; i + 1 < kn; ++i) {
            ktui::PointF p0 = kpt(i), p1 = kpt(i + 1);
            float mid_y = (p0.y + p1.y) * 0.5f;
            float fh = std::max(0.0f, box.max_y - mid_y);
            if (fh > 0.5f) {
                ctx.draw_rect(ktui::Rect::from_xywh(p0.x, mid_y, std::max(1.0f, kdx + 0.5f), fh), k_fill, 0.0f, 0.0f);
            }
            ctx.draw_line(p0, p1, k_line, 1.0f);
        }
    }

    ctx.draw_rect(box, border_c, 0.0f, 1.0f);
}

const ktm::GpuPerformance* current_gpu(const UiAppState& state) {
    if (!state.snapshot) return nullptr;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("gpu:", 0) != 0) return nullptr;
    size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
    const auto& gpus = state.snapshot->performance.gpus;
    return (idx < gpus.size()) ? &gpus[idx] : nullptr;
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
    return "";
}

// Single-chart sync for CPU overall, Disk, Network, Battery
void sync_single_chart(ktui::RenderChart& chart, const UiAppState& state) {
    if (!state.snapshot) return;
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();

    std::vector<ktui::ChartSeries> series;
    if (sel == "cpu") {
        chart.set_title(KTMT("% utilization (60 s)"));
        chart.set_y_range(0.0f, 100.0f);
        series.push_back(ktui::ChartSeries(KTMT("Total utilization"), pad_history_60(perf.cpu.total_history))
                             .color(color_hex(kCpuColor))
                             .stroke_width(1.8f)
                             .fill_area(true));
        if (state.cpu_show_kernel_times.get()) {
            series.push_back(ktui::ChartSeries(KTMT("Kernel time"), pad_history_60(perf.cpu.kernel_history))
                                 .color(color_hex(0xD83B01))
                                 .stroke_width(1.35f)
                                 .dashed(true)
                                 .dash_length(5.0f)
                                 .dash_gap(4.0f)
                                 .fill_area(true));
        }
    } else if (sel == "battery") {
        chart.set_title(KTMT("Battery level % (60 s)"));
        chart.set_y_range(0.0f, 100.0f);
        series.push_back(ktui::ChartSeries(KTMT("Charge"), pad_history_60(perf.battery.charge_history))
                             .color(color_hex(kBatteryColor))
                             .stroke_width(1.8f)
                             .fill_area(true));
    } else if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        if (idx < perf.disks.size()) {
            chart.set_title(KTMT("Active time % (60 s)"));
            chart.set_y_range(0.0f, 100.0f);
            series.push_back(ktui::ChartSeries(KTMT("Active time"), pad_history_60(perf.disks[idx].active_history))
                                 .color(color_hex(kDiskColor))
                                 .stroke_width(1.8f)
                                 .fill_area(true));
        }
    } else if (sel.rfind("net:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) {
            auto recv = pad_history_60(perf.networks[idx].recv_kbps_history);
            auto send = pad_history_60(perf.networks[idx].send_kbps_history);
            float peak = 100.0f;
            for (float v : recv) if (v > peak) peak = v;
            for (float v : send) if (v > peak) peak = v;
            chart.set_title(KTMT("Throughput Kbps (60 s)"));
            chart.set_y_range(0.0f, peak * 1.15f);
            series.push_back(ktui::ChartSeries(KTMT("Receive"), std::move(recv))
                                 .color(color_hex(kNetColor))
                                 .stroke_width(1.8f)
                                 .fill_area(true));
            series.push_back(ktui::ChartSeries(KTMT("Send"), std::move(send))
                                 .color(color_hex(0xE89B3C))
                                 .stroke_width(1.4f)
                                 .dashed(true)
                                 .dash_length(6.0f)
                                 .dash_gap(4.0f)
                                 .fill_area(false));
        }
    }

    if (series.empty()) {
        series.push_back(ktui::ChartSeries(KTMT("Utilization"), std::vector<float>(60, 0.0f))
                             .color(color_hex(kCpuColor))
                             .fill_area(true));
    }
    chart.set_series_immediate(std::move(series));
}

void sync_mem_chart(ktui::RenderChart& chart, const UiAppState& state) {
    if (!state.snapshot) return;
    const auto& mem = state.snapshot->performance.memory;
    chart.set_title(KTMT("Memory usage (") + fmt_bytes(mem.total_physical_bytes) + ")");
    chart.set_y_range(0.0f, 100.0f);
    chart.set_series_immediate({
        ktui::ChartSeries(KTMT("Memory usage"), pad_history_60(mem.history))
            .color(color_hex(kMemColor))
            .stroke_width(1.8f)
            .fill_area(true)
    });
}

void sync_disk_active_chart(ktui::RenderChart& chart, const UiAppState& state) {
    if (!state.snapshot) return;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("disk:", 0) != 0) return;
    size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
    const auto& disks = state.snapshot->performance.disks;
    if (idx >= disks.size()) return;
    chart.set_title(KTMT("Active time % (60 s)"));
    chart.set_y_range(0.0f, 100.0f);
    chart.set_series_immediate({
        ktui::ChartSeries(KTMT("Active time"), pad_history_60(disks[idx].active_history))
            .color(color_hex(kDiskColor))
            .stroke_width(1.6f)
            .fill_area(true)
    });
}

void sync_disk_transfer_chart(ktui::RenderChart& chart, const UiAppState& state) {
    if (!state.snapshot) return;
    const std::string sel = state.perf_selected.get();
    if (sel.rfind("disk:", 0) != 0) return;
    size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
    const auto& disks = state.snapshot->performance.disks;
    if (idx >= disks.size()) return;
    auto rd = pad_history_60(disks[idx].read_kbps_history);
    auto wr = pad_history_60(disks[idx].write_kbps_history);
    float peak_kbps = 100.0f;
    for (float v : rd) if (v > peak_kbps) peak_kbps = v;
    for (float v : wr) if (v > peak_kbps) peak_kbps = v;
    const bool use_mb = (peak_kbps >= 1024.0f);
    if (use_mb) {
        for (float& v : rd) v /= 1024.0f;
        for (float& v : wr) v /= 1024.0f;
        peak_kbps /= 1024.0f;
    }
    char tbuf[96]{};
    std::snprintf(tbuf, sizeof(tbuf), KTMT("Disk transfer rate   max %.1f %s/s"),
                  peak_kbps * 1.15f, use_mb ? "MB" : "KB");
    chart.set_title(tbuf);
    chart.set_y_range(0.0f, peak_kbps * 1.15f);
    chart.set_series_immediate({
        ktui::ChartSeries(KTMT("Read"), std::move(rd))
            .color(color_hex(kDiskColor))
            .stroke_width(1.2f)
            .fill_area(true),
        ktui::ChartSeries(KTMT("Write"), std::move(wr))
            .color(color_hex(0x9BC53D))
            .stroke_width(1.3f)
            .dashed(true)
            .dash_length(6.0f)
            .dash_gap(4.0f)
            .fill_area(false)
    });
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

void sync_gpu_engine_chart(ktui::RenderChart& chart, const UiAppState& state, size_t slot) {
    const auto* g = current_gpu(state);
    if (!g) return;

    static constexpr const char* kFallbackNames[8] = {
        "3D", "Copy", "Overlay", "Video Decode", "Security", "Video Encode", "Video Processing", "VR"
    };
    std::string ename = kFallbackNames[slot % 8];
    double pct = 0.0;
    std::vector<float> vals(60, 0.0f);

    if (const auto* eng = resolve_gpu_slot_engine(state, *g, slot)) {
        ename = eng->name;
        pct = eng->utilization_percent;
        vals = pad_history_60(eng->history);
    } else if (slot == 0) {
        pct = g->overall_utilization;
        vals = pad_history_60(g->overall_history);
    }

    char title_buf[96]{};
    std::snprintf(title_buf, sizeof(title_buf), "%s   %.0f%%", ename.c_str(), pct);
    chart.set_title(title_buf);
    chart.set_y_range(0.0f, 100.0f);
    chart.set_series_immediate({
        ktui::ChartSeries(ename, std::move(vals))
            .color(color_hex(kGpuColor))
            .stroke_width(1.0f)
            .fill_area(true)
    });
}

void sync_gpu_focus_chart(ktui::RenderChart& chart, const UiAppState& state) {
    const auto* g = current_gpu(state);
    if (!g) return;
    std::string wanted = state.gpu_focus_engine.get();
    const ktm::GpuEngineUsage* found = nullptr;
    for (const auto& e : g->engines) {
        if (e.name == wanted) { found = &e; break; }
    }
    if (!found && !g->engines.empty()) found = &g->engines[0];

    std::string ename = found ? found->name : "3D";
    double pct = found ? found->utilization_percent : g->overall_utilization;
    std::vector<float> vals = found ? pad_history_60(found->history) : pad_history_60(g->overall_history);

    char title_buf[96]{};
    std::snprintf(title_buf, sizeof(title_buf), KTMT("%s   %.0f%% (60 s)"), ename.c_str(), pct);
    chart.set_title(title_buf);
    chart.set_y_range(0.0f, 100.0f);
    chart.set_series_immediate({
        ktui::ChartSeries(ename, std::move(vals))
            .color(color_hex(kGpuColor))
            .stroke_width(1.8f)
            .fill_area(true)
    });
}

void sync_gpu_mem_single_chart(ktui::RenderChart& chart, const UiAppState& state, bool dedicated) {
    const auto* g = current_gpu(state);
    if (!g) return;
    chart.set_y_range(0.0f, 100.0f);
    if (dedicated) {
        chart.set_title(std::string(KTMT("Dedicated GPU memory")) + "   " + fmt_bytes(g->dedicated_used_bytes) + " / " + fmt_bytes(g->dedicated_total_bytes));
        chart.set_series_immediate({
            ktui::ChartSeries(KTMT("Dedicated GPU memory"), pad_history_60(g->dedicated_mem_history))
                .color(color_hex(kGpuColor))
                .stroke_width(1.1f)
                .fill_area(true)
        });
    } else {
        chart.set_title(std::string(KTMT("Shared GPU memory")) + "   " + fmt_bytes(g->shared_used_bytes) + " / " + fmt_bytes(g->shared_total_bytes));
        chart.set_series_immediate({
            ktui::ChartSeries(KTMT("Shared GPU memory"), pad_history_60(g->shared_mem_history))
                .color(color_hex(kCpuColor))
                .stroke_width(1.1f)
                .fill_area(true)
        });
    }
}

void paint_gpu_engine_list(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    const auto* g = current_gpu(state);
    if (!g || sz.x < 60.0f || sz.y < 40.0f) return;
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color primary = theme.colors.text_primary;
    const ktui::Color muted = theme.colors.text_secondary;
    const ktui::Color track = theme.is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                            : ktui::Color{0.0f, 0.0f, 0.0f, 0.08f};
    const ktui::Color fill = color_hex(kGpuColor, 0.85f);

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

void paint_cpu_logical_grid(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (!state.snapshot || sz.x < 60.0f || sz.y < 60.0f) return;
    const auto& cpu = state.snapshot->performance.cpu;
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color muted = theme.colors.text_secondary;

    std::string top_l = KTMT("Utilization % over 60 s");
    if (cpu.p_cores > 0 && cpu.e_cores > 0) {
        top_l += "  (" + std::to_string(cpu.p_cores) + "P + " + std::to_string(cpu.e_cores) + "E)";
    }
    ctx.draw_text(top_l, ktui::PointF{0.0f, 0.0f}, 11.5f, muted);
    float rw = ktui::TextMeasure::measure_width("100%", 11.5f);
    ctx.draw_text("100%", ktui::PointF{std::max(0.0f, sz.x - rw), 0.0f}, 11.5f, muted);

    const int n = static_cast<int>(cpu.per_core_history.size());
    if (n <= 0) return;

    const int cols = (n <= 4) ? n : ((n <= 16) ? 4 : ((n <= 20) ? 5 : ((n <= 24) ? 6 : 8)));
    const int rows = (n + cols - 1) / cols;
    const float top_y = 18.0f;
    const float gap = 6.0f;
    const float avail_h = std::max(40.0f, sz.y - top_y);
    const float cw = (sz.x - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
    const float ch = (avail_h - gap * static_cast<float>(rows - 1)) / static_cast<float>(rows);

    const bool show_kern = state.cpu_show_kernel_times.get();
    for (int i = 0; i < n; ++i) {
        int r = i / cols;
        int c = i % cols;
        ktui::Rect cell = ktui::Rect::from_xywh(
            static_cast<float>(c) * (cw + gap),
            top_y + static_cast<float>(r) * (ch + gap),
            cw, ch);
        auto hist = pad_history_60(cpu.per_core_history[static_cast<size_t>(i)]);
        std::vector<float> khist;
        if (show_kern && static_cast<size_t>(i) < cpu.per_core_kernel_history.size()) {
            khist = pad_history_60(cpu.per_core_kernel_history[static_cast<size_t>(i)]);
        }
        draw_sharp_waveform(ctx, cell, hist, 100.0f, kCpuColor, theme.is_dark, true,
                            khist.empty() ? nullptr : &khist);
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
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_use, sz.x - cx), bar.height()), color_hex(kMemColor, 0.55f));
        cx += w_use;
    }
    if (w_mod > 1.0f && cx < sz.x) {
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_mod, sz.x - cx), bar.height()), color_hex(0xE89B3C, 0.60f));
        cx += w_mod;
    }
    if (w_stb > 1.0f && cx < sz.x) {
        ctx.draw_rect(ktui::Rect::from_xywh(cx, bar.min_y, std::min(w_stb, sz.x - cx), bar.height()), color_hex(kCpuColor, 0.35f));
    }
    ctx.draw_rect(bar, color_hex(kMemColor, 0.70f), 0.0f, 1.0f);
}

// Borderless Win11/Argus bottom metrics & hardware specs panel
void paint_win11_stats_panel(UiAppState& state, ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (!state.snapshot || sz.x < 100.0f || sz.y < 60.0f) return;
    const auto& perf = state.snapshot->performance;
    const std::string sel = state.perf_selected.get();
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color primary = theme.colors.text_primary;
    const ktui::Color muted = theme.colors.text_secondary;

    auto draw_kpi = [&](float x, float y, const char* label, const std::string& val) {
        ctx.draw_text(label, ktui::PointF{x, y}, 11.5f, muted);
        ctx.draw_text(val, ktui::PointF{x, y + 16.0f}, 19.0f, primary, ktui::FontWeight::Regular, false, "", true);
    };

    const float right_x = std::clamp(sz.x * 0.45f, 270.0f, 360.0f);
    const float val_x = right_x + 96.0f;
    auto draw_spec = [&](int row_idx, const char* key, const std::string& val) {
        float y = static_cast<float>(row_idx) * 20.0f;
        ctx.draw_text(key, ktui::PointF{right_x, y}, 12.0f, muted);
        ctx.draw_text(val, ktui::PointF{val_x, y}, 12.0f, primary, ktui::FontWeight::Regular, false, "", true);
    };

    char buf[96]{};
    if (sel == "cpu") {
        std::snprintf(buf, sizeof(buf), "%.0f%%", perf.cpu.total_utilization);
        draw_kpi(0.0f, 0.0f, KTMT("Utilization"), buf);
        std::snprintf(buf, sizeof(buf), "%.2f GHz", perf.cpu.current_speed_ghz);
        draw_kpi(76.0f, 0.0f, KTMT("Speed"), buf);
        if (perf.cpu.power_watts >= 0.0) {
            std::snprintf(buf, sizeof(buf), "%.1f W", perf.cpu.power_watts);
            draw_kpi(184.0f, 0.0f, KTMT("Power"), buf);
        }

        draw_kpi(0.0f, 52.0f, KTMT("Processes"), std::to_string(perf.cpu.process_count));
        draw_kpi(76.0f, 52.0f, KTMT("Threads"), std::to_string(perf.cpu.thread_count));
        draw_kpi(152.0f, 52.0f, KTMT("Handles"), std::to_string(perf.cpu.handle_count));
        draw_kpi(0.0f, 104.0f, KTMT("Uptime"), fmt_uptime(perf.cpu.uptime_seconds));

        std::snprintf(buf, sizeof(buf), "%.2f GHz", perf.cpu.base_speed_ghz);
        draw_spec(0, KTMT("Base speed:"), buf);
        draw_spec(1, KTMT("Sockets:"), std::to_string(perf.cpu.sockets));
        std::string cores_str = std::to_string(perf.cpu.physical_cores);
        if (perf.cpu.p_cores > 0 && perf.cpu.e_cores > 0) {
            cores_str += " (" + std::to_string(perf.cpu.p_cores) + "P + " + std::to_string(perf.cpu.e_cores) + "E)";
        }
        draw_spec(2, KTMT("Cores:"), cores_str);
        draw_spec(3, KTMT("Logical processors:"), std::to_string(perf.cpu.logical_processors));
        draw_spec(4, KTMT("Virtualization:"), perf.cpu.virtualization_enabled ? KTMT("Enabled") : KTMT("Disabled"));
        draw_spec(5, KTMT("L1 cache:"), fmt_bytes(perf.cpu.l1_cache_bytes));
        draw_spec(6, KTMT("L2 cache:"), fmt_bytes(perf.cpu.l2_cache_bytes));
        draw_spec(7, KTMT("L3 cache:"), fmt_bytes(perf.cpu.l3_cache_bytes));
    } else if (sel == "mem") {
        draw_kpi(0.0f, 0.0f, KTMT("In use"), fmt_bytes(perf.memory.in_use_bytes));
        draw_kpi(118.0f, 0.0f, KTMT("Available"), fmt_bytes(perf.memory.available_bytes));
        draw_kpi(0.0f, 52.0f, KTMT("Committed"), fmt_bytes(perf.memory.committed_bytes) + "/" + fmt_bytes(perf.memory.commit_limit_bytes));
        draw_kpi(0.0f, 104.0f, KTMT("Cached"), fmt_bytes(perf.memory.cached_bytes));
        draw_kpi(118.0f, 104.0f, KTMT("Paged pool"), fmt_bytes(perf.memory.paged_pool_bytes));

        draw_spec(0, KTMT("Speed:"), std::to_string(perf.memory.speed_mts) + " MT/s");
        draw_spec(1, KTMT("Slots used:"), std::to_string(perf.memory.slots_used) + " / " + std::to_string(perf.memory.slots_total));
        draw_spec(2, KTMT("Form factor:"), perf.memory.form_factor);
        draw_spec(3, KTMT("Hardware reserved:"), fmt_bytes(perf.memory.hardware_reserved_bytes));
        draw_spec(4, KTMT("Non-paged pool:"), fmt_bytes(perf.memory.non_paged_pool_bytes));
        draw_spec(5, KTMT("Modified:"), fmt_bytes(perf.memory.modified_bytes));
    } else if (sel == "battery") {
        const auto& b = perf.battery;
        draw_kpi(0.0f, 0.0f, KTMT("Current charge"), std::to_string(b.charge_percent) + "%");
        std::snprintf(buf, sizeof(buf), "%.1f W", std::abs(b.power_watts));
        draw_kpi(108.0f, 0.0f, b.is_charging ? KTMT("Charge rate") : KTMT("Discharge rate"), buf);
        std::snprintf(buf, sizeof(buf), "%.1f%%", b.health_percent);
        draw_kpi(0.0f, 52.0f, KTMT("Battery health"), buf);
        std::snprintf(buf, sizeof(buf), "%.2f V", b.voltage_v);
        draw_kpi(108.0f, 52.0f, KTMT("Current voltage"), buf);
        draw_kpi(0.0f, 104.0f, KTMT("Estimated time remaining"), b.estimated_remaining_sec > 0 ? fmt_uptime(b.estimated_remaining_sec) : (b.ac_online ? KTMT("Plugged in") : KTMT("Calculating")));

        draw_spec(0, KTMT("Power status:"), b.is_charging ? KTMT("Charging") : (b.ac_online ? KTMT("Full / AC power") : KTMT("On battery")));
        draw_spec(1, KTMT("Design capacity:"), std::to_string(b.design_capacity_mwh) + " mWh");
        draw_spec(2, KTMT("Full charge capacity:"), std::to_string(b.full_charged_capacity_mwh) + " mWh");
        draw_spec(3, KTMT("Remaining capacity:"), std::to_string(b.remaining_capacity_mwh) + " mWh");
        draw_spec(4, KTMT("Cycle count:"), b.cycle_count > 0 ? std::to_string(b.cycle_count) : "-");
    } else if (sel.rfind("disk:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 5, nullptr, 10));
        if (idx < perf.disks.size()) {
            const auto& d = perf.disks[idx];
            std::snprintf(buf, sizeof(buf), "%.0f%%", d.active_time_percent);
            draw_kpi(0.0f, 0.0f, KTMT("Active time"), buf);
            std::snprintf(buf, sizeof(buf), KTMT("%.1f ms"), d.avg_response_time_ms);
            draw_kpi(100.0f, 0.0f, KTMT("Average response time"), buf);
            draw_kpi(0.0f, 52.0f, KTMT("Read speed"), fmt_rate_mb(d.read_bytes_per_sec));
            draw_kpi(120.0f, 52.0f, KTMT("Write speed"), fmt_rate_mb(d.write_bytes_per_sec));
            if (d.temperature_c >= 0.0) {
                std::snprintf(buf, sizeof(buf), "%.0f °C", d.temperature_c);
                draw_kpi(0.0f, 104.0f, KTMT("Disk temperature"), buf);
            }

            draw_spec(0, KTMT("Capacity:"), fmt_bytes(d.capacity_bytes));
            draw_spec(1, KTMT("Formatted:"), fmt_bytes(d.formatted_bytes));
            draw_spec(2, KTMT("System disk:"), d.is_system_disk ? KTMT("Yes") : KTMT("No"));
            draw_spec(3, KTMT("Page file:"), d.has_page_file ? KTMT("Yes") : KTMT("No"));
            draw_spec(4, KTMT("Type:"), media_type_label(d.media_type));
            draw_spec(5, KTMT("SMART status:"), d.smart_healthy ? KTMT("Healthy") : KTMT("Warning"));
        }
    } else if (sel.rfind("net:", 0) == 0) {
        size_t idx = static_cast<size_t>(std::strtoul(sel.c_str() + 4, nullptr, 10));
        if (idx < perf.networks.size()) {
            const auto& n = perf.networks[idx];
            draw_kpi(0.0f, 0.0f, KTMT("Send"), fmt_net_mbps(n.send_bps));
            draw_kpi(120.0f, 0.0f, KTMT("Receive"), fmt_net_mbps(n.recv_bps));

            int r = 0;
            draw_spec(r++, KTMT("Adapter name:"), n.name.empty() ? "-" : n.name);
            if (!n.ssid.empty()) {
                draw_spec(r++, "SSID:", n.ssid);
            }
            draw_spec(r++, KTMT("Connection type:"), n.connection_type);
            draw_spec(r++, KTMT("Link speed:"), fmt_net_mbps(static_cast<double>(n.link_speed_bps)));
            draw_spec(r++, KTMT("IPv4 address:"), n.ipv4_address.empty() ? "-" : n.ipv4_address);
            draw_spec(r++, KTMT("IPv6 address:"), n.ipv6_address.empty() ? "-" : n.ipv6_address);
            if (!n.ssid.empty() || n.signal_strength > 0) {
                const float sy = static_cast<float>(r) * 20.0f;
                ctx.draw_text(KTMT("Signal strength:"), ktui::PointF{right_x, sy}, 12.0f, muted);
                const int bars = static_cast<int>(std::clamp((n.signal_strength + 19u) / 20u, 0u, 5u));
                const ktui::Color bar_on = color_hex(kNetColor);
                const ktui::Color bar_off = theme.is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.16f}
                                                          : ktui::Color{0.0f, 0.0f, 0.0f, 0.16f};
                for (int b = 0; b < 5; ++b) {
                    const float bh = 3.0f + static_cast<float>(b) * 2.4f;
                    const float bx = val_x + static_cast<float>(b) * 5.0f;
                    const float by = sy + 14.0f - bh;
                    ctx.draw_rect(ktui::Rect::from_xywh(bx, by, 3.0f, bh), (b < bars) ? bar_on : bar_off, 0.5f, 0.0f);
                }
                ctx.draw_text(std::to_string(n.signal_strength) + "%",
                              ktui::PointF{val_x + 30.0f, sy}, 12.0f, primary, ktui::FontWeight::Regular, false, "", true);
            }
        }
    } else if (const auto* g = current_gpu(state)) {
        std::snprintf(buf, sizeof(buf), "%.0f%%", g->overall_utilization);
        draw_kpi(0.0f, 0.0f, KTMT("Utilization"), buf);

        if (g->temperature_c >= 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f °C", g->temperature_c);
            draw_kpi(82.0f, 0.0f, KTMT("GPU temperature"), buf);
        } else {
            draw_kpi(82.0f, 0.0f, KTMT("GPU temperature"), KTMT("None"));
        }

        if (g->power_watts >= 0.0) {
            if (g->power_watts > 0.0 && g->power_watts < 1.0) {
                std::snprintf(buf, sizeof(buf), "%.2f W", g->power_watts);
            } else {
                std::snprintf(buf, sizeof(buf), "%.1f W", g->power_watts);
            }
            draw_kpi(168.0f, 0.0f, KTMT("Power"), buf);
        }

        if (g->core_clock_mhz > 0) {
            draw_kpi(0.0f, 52.0f, KTMT("Core clock"), std::to_string(g->core_clock_mhz) + " MHz");
            if (g->mem_clock_mhz > 0) {
                draw_kpi(125.0f, 52.0f, KTMT("Memory clock"), std::to_string(g->mem_clock_mhz) + " MHz");
            }
        } else if (g->mem_clock_mhz > 0) {
            draw_kpi(0.0f, 52.0f, KTMT("Memory clock"), std::to_string(g->mem_clock_mhz) + " MHz");
        } else {
            const uint64_t total_vram_used = g->dedicated_used_bytes + g->shared_used_bytes;
            const uint64_t total_vram_cap = g->dedicated_total_bytes + g->shared_total_bytes;
            draw_kpi(0.0f, 52.0f, KTMT("GPU memory"),
                     fmt_bytes(total_vram_used) + "/" + fmt_bytes(total_vram_cap));
        }
        draw_kpi(0.0f, 104.0f, KTMT("Dedicated / shared VRAM"),
                 fmt_bytes(g->dedicated_used_bytes) + "/" + fmt_bytes(g->dedicated_total_bytes) +
                 "  |  " + fmt_bytes(g->shared_used_bytes) + "/" + fmt_bytes(g->shared_total_bytes));

        int r = 0;
        draw_spec(r++, KTMT("Driver version:"), g->driver_version.empty() ? "-" : g->driver_version);
        if (!g->driver_date.empty()) draw_spec(r++, KTMT("Driver date:"), g->driver_date);
        draw_spec(r++, KTMT("DirectX version:"), g->directx_version.empty() ? "DirectX 12" : g->directx_version);
        if (!g->physical_location.empty()) draw_spec(r++, KTMT("Physical location:"), g->physical_location);
        if (!g->power_source.empty()) draw_spec(r++, KTMT("Power source:"), g->power_source);
        if (g->power_limit_watts > 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f W", g->power_limit_watts);
            draw_spec(r++, KTMT("Power limit:"), buf);
        }
        if (g->max_temp_c > 0.0) {
            std::snprintf(buf, sizeof(buf), "%.0f °C", g->max_temp_c);
            draw_spec(r++, KTMT("Max temperature:"), buf);
        }
        if (g->max_core_clock_mhz > 0) {
            draw_spec(r++, KTMT("Max core clock:"), std::to_string(g->max_core_clock_mhz) + " MHz");
        }
    }
}

bool is_single_chart_mode(const std::string& sel, bool logical_cores) {
    if (sel == "cpu") return !logical_cores;
    return sel == "battery" || sel.rfind("net:", 0) == 0;
}

} // namespace

ktui::WidgetPtr build_performance_page(UiAppState& state) {
    auto last_card_click_key = std::make_shared<std::string>();
    auto last_card_click_ts = std::make_shared<std::chrono::steady_clock::time_point>();
    auto make_device_card = [&state, last_card_click_key, last_card_click_ts](std::string key, std::string title, uint32_t accent_rgb,
                                std::function<std::vector<float>(const ktm::PerformanceSnapshot&)> hist_fn,
                                std::function<std::string(const ktm::PerformanceSnapshot&)> line1_fn,
                                std::function<std::string(const ktm::PerformanceSnapshot&)> line2_fn) -> ktui::WidgetPtr {
        const bool is_net_card = (key.rfind("net:", 0) == 0);
        auto sync_mini = [&state, accent_rgb, hist_fn, is_net_card](ktui::RenderChart& ch) {
            if (!state.snapshot) return;
            auto vals = hist_fn(state.snapshot->performance);
            float max_v = is_net_card ? 10.0f : 100.0f;
            for (float v : vals) {
                if (v > max_v) max_v = is_net_card ? (v * 1.15f) : v;
            }
            ch.set_y_range(0.0f, max_v);
            ch.set_series_immediate({
                ktui::ChartSeries("")
                    .color(color_hex(accent_rgb))
                    .fill_area(true)
                    .values(std::move(vals))
            });
        };
        return ktui::ContextMenuArea {
            ktui::Box {
                ktui::HStack {
                    ktui::Chart(ktui::ChartType::Waveform)
                        .width(56.0f)
                        .height(40.0f)
                        .compact(true)
                        .corner_radius(0.0f)
                        .y_range(0.0f, 100.0f)
                        .show_grid(false)
                        .show_legend(false)
                        .show_tooltip(false)
                        .live(false)
                        .bind(state.rev, [sync_mini](ktui::RenderChart& ch, uint64_t) {
                            sync_mini(ch);
                        }),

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
            .padding(6.0f, 8.0f)
            .pointer_reveal(true)
            .bind(state.perf_selected, [key](ktui::RenderDecoratedBox& b, const std::string& cur) {
                const bool dark = ktui::ThemeContext::current().is_dark;
                if (cur == key) {
                    b.set_background_color(dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                                : ktui::Color{0.0f, 0.0f, 0.0f, 0.06f});
                } else {
                    b.set_background_color(ktui::Color::transparent());
                }
            })
            .on_click([&state, key, last_card_click_key, last_card_click_ts]() {
                const auto now = std::chrono::steady_clock::now();
                const auto dbl_ms = static_cast<long long>(::GetDoubleClickTime());
                const bool same_key = (*last_card_click_key == key);
                const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_card_click_ts).count();
                state.perf_selected.set(key);
                if (same_key && dt_ms > 0 && dt_ms <= dbl_ms) {
                    last_card_click_key->clear();
                    toggle_perf_summary_view(state, 1);
                } else {
                    *last_card_click_key = key;
                    *last_card_click_ts = now;
                }
            })
        }
        .items_builder([&state, key]() -> std::vector<ktui::MenuFlyoutItem> {
            state.perf_selected.set(key);
            const int sm = state.perf_summary_mode.get();
            const int sp = state.update_speed_idx.get();
            return {
                make_inline_action_row({
                    {KTMT("Summary view (left list)"), menu_icons::kViewMode, [&state]() { toggle_perf_summary_view(state, 1); }, false, false, sm == 1},
                    {KTMT("Graph summary view (right chart)"), menu_icons::kChart, [&state]() { toggle_perf_summary_view(state, 2); }, false, false, sm == 2}
                }),
                ktui::MenuFlyoutItem::separator(),
                make_compact_choice_row({
                    {KTMT("High"), "", [&state]() { apply_update_speed(state, 0); }, false, false, sp == 0},
                    {KTMT("Normal"), "", [&state]() { apply_update_speed(state, 1); }, false, false, sp == 1},
                    {KTMT("Low"), "", [&state]() { apply_update_speed(state, 2); }, false, false, sp == 2},
                    {KTMT("Paused"), "", [&state]() { apply_update_speed(state, 3); }, false, false, sp == 3}
                })
            };
        });
    };

    auto build_sidebar_sig = [](const ktm::PerformanceSnapshot& p) -> std::string {
        size_t conn_nets = 0;
        for (const auto& n : p.networks) {
            if (n.connected) ++conn_nets;
        }
        return std::to_string(p.disks.size()) + "|" +
               std::to_string(conn_nets) + "|" +
               std::to_string(p.networks.size()) + "|" +
               std::to_string(p.gpus.size()) + "|" +
               (p.battery.present ? "1" : "0");
    };

    auto build_sidebar_stack = [&state, make_device_card]() -> ktui::WidgetPtr {
        std::vector<ktui::WidgetPtr> sidebar_items;
        sidebar_items.push_back(make_device_card(
            "cpu", "CPU", kCpuColor,
            [](const ktm::PerformanceSnapshot& p) { return pad_history_60(p.cpu.total_history); },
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
            nullptr));

        sidebar_items.push_back(make_device_card(
            "mem", KTMT("Memory"), kMemColor,
            [](const ktm::PerformanceSnapshot& p) { return pad_history_60(p.memory.history); },
            [](const ktm::PerformanceSnapshot& p) {
                char b[64]{};
                std::snprintf(b, sizeof(b), "%s/%s (%.0f%%)",
                              fmt_bytes(p.memory.in_use_bytes).c_str(),
                              fmt_bytes(p.memory.total_physical_bytes).c_str(),
                              p.memory.utilization_percent);
                return std::string(b);
            },
            nullptr));

        if (state.snapshot) {
            const auto& perf = state.snapshot->performance;
            for (size_t i = 0; i < perf.disks.size(); ++i) {
                sidebar_items.push_back(make_device_card(
                    "disk:" + std::to_string(i), format_disk_title(perf.disks[i]), kDiskColor,
                    [i](const ktm::PerformanceSnapshot& p) {
                        return (i < p.disks.size()) ? pad_history_60(p.disks[i].active_history) : std::vector<float>(60, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.disks.size()) return "";
                        std::string s = std::string(media_type_label(p.disks[i].media_type)) + " " + fmt_percent(p.disks[i].active_time_percent, 0);
                        if (p.disks[i].temperature_c >= 0.0) {
                            char tb[24]{};
                            std::snprintf(tb, sizeof(tb), " %.0f °C", p.disks[i].temperature_c);
                            s += tb;
                        }
                        return s;
                    },
                    nullptr));
            }
            // Only show connected (active) network adapters, matching Windows 11 Task Manager
            size_t shown_nets = 0;
            for (size_t i = 0; i < perf.networks.size(); ++i) {
                if (!perf.networks[i].connected) continue;
                ++shown_nets;
                sidebar_items.push_back(make_device_card(
                    "net:" + std::to_string(i), perf.networks[i].name, kNetColor,
                    [i](const ktm::PerformanceSnapshot& p) {
                        return (i < p.networks.size()) ? pad_history_60(p.networks[i].recv_kbps_history) : std::vector<float>(60, 0.0f);
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.networks.size()) return "";
                        return p.networks[i].ssid.empty() ? p.networks[i].description : p.networks[i].ssid;
                    },
                    [i](const ktm::PerformanceSnapshot& p) -> std::string {
                        if (i >= p.networks.size()) return "";
                        return KTMT("Recv ") + fmt_net_mbps(p.networks[i].recv_bps) + KTMT(" send ") + fmt_net_mbps(p.networks[i].send_bps);
                    }));
            }
            if (shown_nets == 0 && !perf.networks.empty()) {
                sidebar_items.push_back(make_device_card(
                    "net:0", perf.networks[0].name, kNetColor,
                    [](const ktm::PerformanceSnapshot& p) {
                        return !p.networks.empty() ? pad_history_60(p.networks[0].recv_kbps_history) : std::vector<float>(60, 0.0f);
                    },
                    [](const ktm::PerformanceSnapshot& p) -> std::string {
                        return !p.networks.empty() ? p.networks[0].description : "";
                    },
                    [](const ktm::PerformanceSnapshot&) -> std::string { return KTMT("Not connected"); }));
            }
            for (size_t i = 0; i < perf.gpus.size(); ++i) {
                sidebar_items.push_back(make_device_card(
                    "gpu:" + std::to_string(i), "GPU " + std::to_string(perf.gpus[i].index), kGpuColor,
                    [i](const ktm::PerformanceSnapshot& p) {
                        return (i < p.gpus.size()) ? pad_history_60(p.gpus[i].overall_history) : std::vector<float>(60, 0.0f);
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
                    }));
            }
            if (perf.battery.present) {
                sidebar_items.push_back(make_device_card(
                    "battery", KTMT("Battery"), kBatteryColor,
                    [](const ktm::PerformanceSnapshot& p) { return pad_history_60(p.battery.charge_history); },
                    [](const ktm::PerformanceSnapshot& p) {
                        std::string s = std::to_string(p.battery.charge_percent) + "% ";
                        s += p.battery.is_charging ? KTMT("Charging") : (p.battery.ac_online ? KTMT("Full") : KTMT("Discharging"));
                        return s;
                    },
                    nullptr));
            }
        }

        return ktui::VStack(std::move(sidebar_items))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(2.0f);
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
        .bind(state.rev, [&state, build_sidebar_sig, build_sidebar_stack, last_dev_sig, sidebar_widget_holder](ktui::RenderDecoratedBox& box, uint64_t) {
            if (!state.snapshot) return;
            std::string sig = build_sidebar_sig(state.snapshot->performance);
            if (sig != *last_dev_sig) {
                *last_dev_sig = std::move(sig);
                *sidebar_widget_holder = build_sidebar_stack();
                box.set_child_box((*sidebar_widget_holder)->create_render_node());
            }
        })
    }.reserve_scrollbar_space(true);

    auto make_gpu_engine_chart = [&](size_t slot) -> ktui::WidgetPtr {
        return ktui::Expanded {
            ktui::ContextMenuArea {
                ktui::Chart(ktui::ChartType::Waveform)
                    .height(-1.0f)
                    .y_range(0.0f, 100.0f)
                    .show_grid(false)
                    .show_legend(false)
                    .show_tooltip(true)
                    .title_font_size(11.0f)
                    .live(false)
                    .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                        if (state.perf_selected.get().rfind("gpu:", 0) == 0 && state.gpu_view_mode.get() == 0) {
                            ch.set_stream_scroll_phase(phase);
                        }
                    })
                    .bind(state.rev, [&state, slot](ktui::RenderChart& ch, uint64_t) {
                        if (state.perf_selected.get().rfind("gpu:", 0) == 0 && state.gpu_view_mode.get() == 0) {
                            sync_gpu_engine_chart(ch, state, slot);
                        }
                    })
                    .bind(state.perf_selected, [&state, slot](ktui::RenderChart& ch, const std::string&) {
                        sync_gpu_engine_chart(ch, state, slot);
                    })
                    .bind(state.gpu_slots_rev, [&state, slot](ktui::RenderChart& ch, uint64_t) {
                        sync_gpu_engine_chart(ch, state, slot);
                    })
            }
            .items_builder([&state, slot]() -> std::vector<ktui::MenuFlyoutItem> {
                std::vector<ktui::MenuFlyoutItem> items;
                const int vm = state.gpu_view_mode.get();
                items.push_back(make_compact_choice_row({
                    {KTMT("Grid"), "", [&state]() { state.gpu_view_mode.set(0); }, false, false, vm == 0},
                    {KTMT("Focus"), "", [&state]() { state.gpu_view_mode.set(1); }, false, false, vm == 1},
                    {KTMT("List"), "", [&state]() { state.gpu_view_mode.set(2); }, false, false, vm == 2}
                }));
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
                        items.push_back(ktui::MenuFlyoutItem::separator());
                        items.push_back(ktui::MenuFlyoutItem(KTMT("Switch engine for this slot"))
                            .svg(menu_icons::kChip)
                            .sub_items(std::move(eng_items)));
                    }
                }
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

    // Layer 1: Single built-in Chart with 24 FPS smooth scrolling (CPU overall, Disk, Network, Battery)
    auto layer_single_chart = ktui::Visibility {
        ktui::Chart(ktui::ChartType::Waveform)
            .title(KTMT("% utilization (60 s)"))
            .height(-1.0f)
            .y_range(0.0f, 100.0f)
            .show_grid(true)
            .show_legend(true)
            .show_tooltip(true)
            .live(false)
            .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                if (is_single_chart_mode(state.perf_selected.get(), state.cpu_show_logical_cores.get())) {
                    ch.set_stream_scroll_phase(phase);
                }
            })
            .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                if (is_single_chart_mode(state.perf_selected.get(), state.cpu_show_logical_cores.get())) {
                    sync_single_chart(ch, state);
                }
            })
            .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                sync_single_chart(ch, state);
            })
            .bind(state.cpu_show_kernel_times, [&state](ktui::RenderChart& ch, bool) {
                sync_single_chart(ch, state);
            })
    }
    .visible(true)
    .bind(state.perf_selected, [&state](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(is_single_chart_mode(sel, state.cpu_show_logical_cores.get()));
    })
    .bind(state.cpu_show_logical_cores, [&state](ktui::RenderVisibility& v, bool lc) {
        v.set_visible(is_single_chart_mode(state.perf_selected.get(), lc));
    });

    // Layer 2: CPU Logical Processors full grid — 100% native ktui::Chart controls
    const size_t logical_cores = std::clamp<size_t>(
        (state.snapshot && state.snapshot->performance.cpu.logical_processors > 0)
            ? static_cast<size_t>(state.snapshot->performance.cpu.logical_processors)
            : static_cast<size_t>(std::max(1u, std::thread::hardware_concurrency())),
        1, 64);
    const size_t cpu_grid_cols = (logical_cores <= 4) ? 2 : ((logical_cores <= 16) ? 4 : ((logical_cores <= 20) ? 5 : 8));
    const size_t cpu_grid_rows = (logical_cores + cpu_grid_cols - 1) / cpu_grid_cols;

    auto sync_cpu_core_chart = [&state](ktui::RenderChart& ch, size_t core_idx) {
        if (!state.snapshot) return;
        const auto& cpu = state.snapshot->performance.cpu;
        if (core_idx >= cpu.per_core_history.size()) return;
        const double pct = (core_idx < cpu.per_core_utilization.size()) ? cpu.per_core_utilization[core_idx] : 0.0;
        char tbuf[32]{};
        std::snprintf(tbuf, sizeof(tbuf), "CPU %zu  %.0f%%", core_idx, pct);
        ch.set_title(tbuf);
        ch.set_y_range(0.0f, 100.0f);

        std::vector<ktui::ChartSeries> series;
        series.push_back(
            ktui::ChartSeries(KTMT("Total utilization"))
                .color(color_hex(kCpuColor))
                .stroke_width(1.0f)
                .fill_area(true)
                .values(pad_history_60(cpu.per_core_history[core_idx]))
        );

        if (state.cpu_show_kernel_times.get() && core_idx < cpu.per_core_kernel_history.size()) {
            series.push_back(
                ktui::ChartSeries(KTMT("Kernel time"))
                    .color(ktui::Color{0.92f, 0.34f, 0.24f, 0.92f})
                    .stroke_width(1.1f)
                    .dashed(true)
                    .dash_length(4.0f)
                    .dash_gap(3.0f)
                    .fill_area(true)
                    .values(pad_history_60(cpu.per_core_kernel_history[core_idx]))
            );
        }
        ch.set_series_immediate(std::move(series));
    };

    std::vector<ktui::WidgetPtr> cpu_row_widgets;
    cpu_row_widgets.reserve(cpu_grid_rows);
    for (size_t r = 0; r < cpu_grid_rows; ++r) {
        std::vector<ktui::WidgetPtr> row_cells;
        row_cells.reserve(cpu_grid_cols);
        for (size_t c = 0; c < cpu_grid_cols; ++c) {
            const size_t core_idx = r * cpu_grid_cols + c;
            if (core_idx < logical_cores) {
                row_cells.push_back(
                    ktui::Expanded {
                        ktui::Chart(ktui::ChartType::Waveform)
                            .title("CPU " + std::to_string(core_idx))
                            .height(-1.0f)
                            .y_range(0.0f, 100.0f)
                            .show_grid(false)
                            .show_legend(false)
                            .show_tooltip(true)
                            .title_font_size(11.0f)
                            .live(false)
                            .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                                if (state.perf_selected.get() == "cpu" && state.cpu_show_logical_cores.get()) {
                                    ch.set_stream_scroll_phase(phase);
                                }
                            })
                            .bind(state.rev, [&state, sync_cpu_core_chart, core_idx](ktui::RenderChart& ch, uint64_t) {
                                if (state.perf_selected.get() == "cpu" && state.cpu_show_logical_cores.get()) {
                                    sync_cpu_core_chart(ch, core_idx);
                                }
                            })
                            .bind(state.cpu_show_kernel_times, [sync_cpu_core_chart, core_idx](ktui::RenderChart& ch, bool) {
                                sync_cpu_core_chart(ch, core_idx);
                            })
                    }
                );
            } else {
                row_cells.push_back(ktui::Expanded { ktui::Box{} });
            }
        }
        cpu_row_widgets.push_back(
            ktui::Expanded {
                ktui::HStack(std::move(row_cells))
                    .spacing(6.0f)
                    .align_items(ktui::AlignItems::Stretch)
            }
        );
    }

    auto layer_cpu_cores = ktui::Visibility {
        ktui::VStack(std::move(cpu_row_widgets))
            .spacing(6.0f)
            .align_items(ktui::AlignItems::Stretch)
    }
    .visible(false)
    .bind(state.perf_selected, [&state](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel == "cpu" && state.cpu_show_logical_cores.get());
    })
    .bind(state.cpu_show_logical_cores, [&state](ktui::RenderVisibility& v, bool lc) {
        v.set_visible(state.perf_selected.get() == "cpu" && lc);
    });

    // Layer 3: Memory built-in Chart (60 FPS smooth) + Memory Composition Bar
    auto layer_memory = ktui::Visibility {
        ktui::VStack {
            ktui::Expanded {
                ktui::Chart(ktui::ChartType::Waveform)
                    .title(KTMT("Memory usage"))
                    .height(-1.0f)
                    .y_range(0.0f, 100.0f)
                    .show_grid(true)
                    .show_legend(true)
                    .show_tooltip(true)
                    .live(false)
                    .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                        if (state.perf_selected.get() == "mem") {
                            ch.set_stream_scroll_phase(phase);
                        }
                    })
                    .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                        if (state.perf_selected.get() == "mem") {
                            sync_mem_chart(ch, state);
                        }
                    })
                    .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                        sync_mem_chart(ch, state);
                    })
            },
            ktui::Canvas([&state](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                paint_memory_composition_bar(state, ctx, sz);
            })
            .height(50.0f)
            .corner_radius(0.0f)
            .border_width(0.0f)
            .background_color(ktui::Color::transparent())
            .border_color(ktui::Color::transparent())
            .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(8.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel == "mem");
    });

    // Layer 3b: Disk (Top: Active Time %, Bottom: Disk Transfer Rate Read/Write) — 1:1 with Win11 Task Manager
    auto layer_disk = ktui::Visibility {
        ktui::VStack {
            ktui::Expanded {
                ktui::Chart(ktui::ChartType::Waveform)
                    .title(KTMT("Active time % (60 s)"))
                    .height(-1.0f)
                    .y_range(0.0f, 100.0f)
                    .show_grid(true)
                    .show_legend(true)
                    .show_tooltip(true)
                    .live(false)
                    .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                        if (state.perf_selected.get().rfind("disk:", 0) == 0) {
                            ch.set_stream_scroll_phase(phase);
                        }
                    })
                    .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                        if (state.perf_selected.get().rfind("disk:", 0) == 0) {
                            sync_disk_active_chart(ch, state);
                        }
                    })
                    .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                        sync_disk_active_chart(ch, state);
                    })
            },
            ktui::Chart(ktui::ChartType::Waveform)
                .title(KTMT("Disk transfer rate"))
                .height(96.0f)
                .y_range(0.0f, 100.0f)
                .show_grid(false)
                .show_legend(true)
                .show_tooltip(true)
                .title_font_size(11.0f)
                .live(false)
                .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                    if (state.perf_selected.get().rfind("disk:", 0) == 0) {
                        ch.set_stream_scroll_phase(phase);
                    }
                })
                .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                    if (state.perf_selected.get().rfind("disk:", 0) == 0) {
                        sync_disk_transfer_chart(ch, state);
                    }
                })
                .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                    sync_disk_transfer_chart(ch, state);
                })
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(8.0f)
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

    auto gpu_engine_focus = ktui::Visibility {
        ktui::Chart(ktui::ChartType::Waveform)
            .height(-1.0f)
            .y_range(0.0f, 100.0f)
            .show_grid(true)
            .show_legend(true)
            .show_tooltip(true)
            .live(false)
            .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                if (state.perf_selected.get().rfind("gpu:", 0) == 0 && state.gpu_view_mode.get() == 1) {
                    ch.set_stream_scroll_phase(phase);
                }
            })
            .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                if (state.perf_selected.get().rfind("gpu:", 0) == 0 && state.gpu_view_mode.get() == 1) {
                    sync_gpu_focus_chart(ch, state);
                }
            })
            .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) { sync_gpu_focus_chart(ch, state); })
            .bind(state.gpu_focus_engine, [&state](ktui::RenderChart& ch, const std::string&) { sync_gpu_focus_chart(ch, state); })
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

    auto layer_gpu = ktui::Visibility {
        ktui::VStack {
            ktui::Expanded {
                ktui::ZStack {
                    std::move(gpu_engine_grid),
                    std::move(gpu_engine_focus),
                    std::move(gpu_engine_list)
                }.fit(ktui::StackFit::Expand)
            },
            ktui::Chart(ktui::ChartType::Waveform)
                .title(KTMT("Dedicated GPU memory"))
                .height(74.0f)
                .y_range(0.0f, 100.0f)
                .show_grid(false)
                .show_legend(true)
                .show_tooltip(true)
                .title_font_size(11.0f)
                .live(false)
                .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                    if (state.perf_selected.get().rfind("gpu:", 0) == 0) {
                        ch.set_stream_scroll_phase(phase);
                    }
                })
                .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                    if (state.perf_selected.get().rfind("gpu:", 0) == 0) {
                        sync_gpu_mem_single_chart(ch, state, true);
                    }
                })
                .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                    sync_gpu_mem_single_chart(ch, state, true);
                }),
            ktui::Chart(ktui::ChartType::Waveform)
                .title(KTMT("Shared GPU memory"))
                .height(74.0f)
                .y_range(0.0f, 100.0f)
                .show_grid(false)
                .show_legend(true)
                .show_tooltip(true)
                .title_font_size(11.0f)
                .live(false)
                .bind(state.chart_scroll_phase, [&state](ktui::RenderChart& ch, float phase) {
                    if (state.perf_selected.get().rfind("gpu:", 0) == 0) {
                        ch.set_stream_scroll_phase(phase);
                    }
                })
                .bind(state.rev, [&state](ktui::RenderChart& ch, uint64_t) {
                    if (state.perf_selected.get().rfind("gpu:", 0) == 0) {
                        sync_gpu_mem_single_chart(ch, state, false);
                    }
                })
                .bind(state.perf_selected, [&state](ktui::RenderChart& ch, const std::string&) {
                    sync_gpu_mem_single_chart(ch, state, false);
                })
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(6.0f)
    }
    .visible(false)
    .bind(state.perf_selected, [](ktui::RenderVisibility& v, const std::string& sel) {
        v.set_visible(sel.rfind("gpu:", 0) == 0);
    });

    auto last_chart_click_ts = std::make_shared<std::chrono::steady_clock::time_point>();
    // Right pane fills 100% height: Header on top, Expanded chart area in middle, Stats anchored at bottom!
    auto right_pane = ktui::ContextMenuArea {
        ktui::Box {
            ktui::VStack {
                ktui::Visibility {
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
                    }.align_items(ktui::AlignItems::Center)
                }
                .visible(true)
                .bind(state.perf_summary_mode, [](ktui::RenderVisibility& v, int m) {
                    v.set_visible(m != 2);
                }),

                ktui::Expanded {
                    ktui::Box {
                        ktui::ZStack {
                            std::move(layer_single_chart),
                            std::move(layer_cpu_cores),
                            std::move(layer_memory),
                            std::move(layer_disk),
                            std::move(layer_gpu)
                        }.fit(ktui::StackFit::Expand)
                    }
                    .background_color(ktui::Color::transparent())
                    .on_click([&state, last_chart_click_ts]() {
                        const auto now = std::chrono::steady_clock::now();
                        const auto dbl_ms = static_cast<long long>(::GetDoubleClickTime());
                        const auto dt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - *last_chart_click_ts).count();
                        if (dt_ms > 0 && dt_ms <= dbl_ms) {
                            *last_chart_click_ts = std::chrono::steady_clock::time_point{};
                            toggle_perf_summary_view(state, 2);
                        } else {
                            *last_chart_click_ts = now;
                        }
                    })
                },

                ktui::Visibility {
                    ktui::Canvas([&state](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                        paint_win11_stats_panel(state, ctx, sz);
                    })
                    .height(166.0f)
                    .corner_radius(0.0f)
                    .border_width(0.0f)
                    .background_color(ktui::Color::transparent())
                    .border_color(ktui::Color::transparent())
                    .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
                    .bind(state.perf_selected, [](ktui::RenderCanvas& c, const std::string&) { c.mark_needs_paint(); })
                }
                .visible(true)
                .bind(state.perf_summary_mode, [](ktui::RenderVisibility& v, int m) {
                    v.set_visible(m != 2);
                })
            }
            .align_items(ktui::AlignItems::Stretch)
            .spacing(10.0f)
        }.padding(10.0f, 18.0f)
    }
    .items_builder([&state]() -> std::vector<ktui::MenuFlyoutItem> {
        std::vector<ktui::MenuFlyoutItem> items;
        const std::string sel = state.perf_selected.get();
        const int sm = state.perf_summary_mode.get();
        const int sp = state.update_speed_idx.get();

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
            } else if (const auto* g = current_gpu(state)) {
                std::snprintf(b, sizeof(b), KTMT("\tUtilization:\t%.0f%%\r\n\tTemperature:\t%.0f °C\r\n\tPower:\t%.1f W\r\n\tCore clock:\t%u MHz\r\n\tMemory clock:\t%u MHz\r\n"),
                              g->overall_utilization, g->temperature_c, g->power_watts,
                              g->core_clock_mhz, g->mem_clock_mhz);
                text += b;
            }
            copy_text_to_clipboard(text);
        };

        items.push_back(make_action_tile_bar({
            {KTMT("Copy summary"), menu_icons::kCopy, copy_perf_summary},
            {KTMT("Graph summary"), menu_icons::kChart, [&state]() { toggle_perf_summary_view(state, 2); }, false, false, sm == 2},
            {KTMT("Resource Monitor"), menu_icons::kMonitor, []() {
                notify_status(KTMT("Open Resource Monitor"), ktm::SystemController::open_resource_monitor());
            }}
        }));
        items.push_back(ktui::MenuFlyoutItem::separator());

        if (sel == "cpu") {
            const bool lc = state.cpu_show_logical_cores.get();
            const bool kt = state.cpu_show_kernel_times.get();
            items.push_back(make_compact_choice_row({
                {KTMT("Overall utilization"), "", [&state]() { state.cpu_show_logical_cores.set(false); }, false, false, !lc},
                {KTMT("Logical processors"), "", [&state]() { state.cpu_show_logical_cores.set(true); }, false, false, lc}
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
            items.push_back(make_compact_choice_row({
                {KTMT("Grid"), "", [&state]() { state.gpu_view_mode.set(0); }, false, false, vm == 0},
                {KTMT("Focus"), "", [&state]() { state.gpu_view_mode.set(1); }, false, false, vm == 1},
                {KTMT("List"), "", [&state]() { state.gpu_view_mode.set(2); }, false, false, vm == 2}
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

        items.push_back(make_compact_choice_row({
            {KTMT("High"), "", [&state]() { apply_update_speed(state, 0); }, false, false, sp == 0},
            {KTMT("Normal"), "", [&state]() { apply_update_speed(state, 1); }, false, false, sp == 1},
            {KTMT("Low"), "", [&state]() { apply_update_speed(state, 2); }, false, false, sp == 2},
            {KTMT("Paused"), "", [&state]() { apply_update_speed(state, 3); }, false, false, sp == 3}
        }));
        items.push_back(
            ktui::MenuFlyoutItem(KTMT("Summary view (left list)"))
                .is_checkable(true)
                .checked(sm == 1)
                .on_click([&state]() { toggle_perf_summary_view(state, 1); }));
        return items;
    });

    // Keep all widgets inside one permanent KTUI widget tree (never orphan BindingGroups!)
    return ktui::HStack {
        ktui::Visibility {
            ktui::Box { std::move(left_pane) }
                .width(248.0f)
                .bind(state.perf_summary_mode, [](ktui::RenderDecoratedBox& b, int m) {
                    b.set_width(m == 1 ? 284.0f : 248.0f);
                })
        }
        .visible(true)
        .bind(state.perf_summary_mode, [](ktui::RenderVisibility& v, int m) {
            v.set_visible(m != 2);
        }),

        ktui::Visibility {
            ktui::Box()
                .width(1.0f)
                .background_color(ktui::Color{0.5f, 0.5f, 0.5f, 0.14f})
        }
        .visible(true)
        .bind(state.perf_summary_mode, [](ktui::RenderVisibility& v, int m) {
            v.set_visible(m == 0);
        }),

        ktui::Expanded {
            ktui::Visibility { std::move(right_pane) }
                .visible(true)
                .bind(state.perf_summary_mode, [](ktui::RenderVisibility& v, int m) {
                    v.set_visible(m != 1);
                })
        }
    }
    .spacing(0.0f)
    .align_items(ktui::AlignItems::Stretch);
}

} // namespace ktm::ui
