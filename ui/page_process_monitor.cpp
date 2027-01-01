#include "ui_state.hpp"
#include "context_menu_kit.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace ktm::ui {

namespace {

constexpr size_t kMaxHistoryPoints = ktm::ui::kMonitorHistoryCapacity;

void push_history(std::vector<float>& hist, float val) {
    if (!std::isfinite(val) || val < 0.0f) val = 0.0f;
    if (hist.size() >= kMaxHistoryPoints) {
        hist.erase(hist.begin(), hist.begin() + static_cast<ptrdiff_t>(hist.size() - kMaxHistoryPoints + 1));
    }
    hist.push_back(val);
}

std::vector<float> pad_window(const std::vector<float>& src, size_t n) {
    return history_window(src, n);
}

ktui::Color hex_color(uint32_t rgb, float a = 1.0f) noexcept {
    return ktui::Color{
        static_cast<float>((rgb >> 16) & 0xFF) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
        static_cast<float>(rgb & 0xFF) / 255.0f,
        a
    };
}

std::shared_ptr<MonitoredProcessState> find_monitored(const UiAppState& state, uint32_t pid) noexcept {
    for (const auto& mp : state.monitored_procs) {
        if (mp && mp->pid == pid) return mp;
    }
    return nullptr;
}

bool matches_instance(const MonitoredProcessState& mp, const ProcessInfo& process) {
    return mp.pid == process.pid && process.create_time_100ns != 0 &&
           (!mp.has_sample || mp.latest.create_time_100ns == process.create_time_100ns);
}

void record_sample(MonitoredProcessState& mp, const ktm::ProcessInfo& p, uint64_t timestamp_ms) {
    mp.sample_times_ms.push(timestamp_ms);
    mp.latest = p;
    mp.has_sample = true;
    push_history(mp.cpu_history, static_cast<float>(std::clamp(p.cpu_percent, 0.0, 100.0)));
    push_history(mp.mem_priv_history, static_cast<float>(static_cast<double>(p.private_working_set_bytes) / (1024.0 * 1024.0)));
    push_history(mp.mem_ws_history, static_cast<float>(static_cast<double>(p.working_set_bytes) / (1024.0 * 1024.0)));
    push_history(mp.io_read_history, static_cast<float>(p.disk_read_bytes_per_sec / 1024.0));
    push_history(mp.io_write_history, static_cast<float>(p.disk_write_bytes_per_sec / 1024.0));
    push_history(mp.net_recv_history, static_cast<float>(p.network_recv_bytes_per_sec / 1024.0));
    push_history(mp.net_send_history, static_cast<float>(p.network_send_bytes_per_sec / 1024.0));
    push_history(mp.gpu_history, static_cast<float>(std::clamp(p.gpu_percent, 0.0, 100.0)));
}

void sync_etw_mask(MonitoredProcessState& mp) {
    if (!mp.etw_monitor) return;
    uint32_t mask = ktm::EtwCat_None;
    switch (mp.main_section.get()) {
        case 1: mask = ktm::EtwCat_FileIo; break;
        case 2:
            mask = ktm::EtwCat_ThreadModule;
            mp.etw_monitor->refresh_threads_and_modules();
            break;
        case 3: mask = ktm::EtwCat_NetDns; break;
        default: mask = ktm::EtwCat_None; break;
    }
    mp.etw_monitor->set_enabled_mask(mask);
    mp.etw_snapshot = mp.etw_monitor->snapshot();
}

std::string fmt_count(uint64_t n) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(n));
    return buf;
}

std::string fmt_hex64(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(v));
    return buf;
}

std::string fmt_status_code(uint32_t st) {
    if (st == 0) return "OK";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08X", st);
    return buf;
}

std::string fmt_kbps_peak(float kbps) {
    if (kbps >= 1024.0f) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.1f MB/s", static_cast<double>(kbps) / 1024.0);
        return buf;
    }
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.0f KB/s", static_cast<double>(kbps));
    return buf;
}

std::string fmt_mb_peak(float mb) {
    if (mb >= 1024.0f) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.1f GB", static_cast<double>(mb) / 1024.0);
        return buf;
    }
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.0f MB", static_cast<double>(mb));
    return buf;
}

bool contains_icase(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        hay.begin(), hay.end(), needle.begin(), needle.end(),
        [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) ==
                   std::tolower(static_cast<unsigned char>(b));
        });
    return it != hay.end();
}

uint32_t tab_accent(int tab) noexcept {
    switch (tab) {
        case 0: return perf_metric_color(kPerfColorCpu);
        case 1: return perf_metric_color(kPerfColorMem);
        case 2: return perf_metric_color(kPerfColorDisk);
        case 3: return perf_metric_color(kPerfColorNet);
        case 4: return perf_metric_color(kPerfColorGpu);
        default: return perf_metric_color(kPerfColorCpu);
    }
}

std::string tab_summary_value(const MonitoredProcessState& mp, int tab) {
    if (!mp.has_sample) return "--";
    const auto& p = mp.latest;
    switch (tab) {
        case 0: return fmt_percent(p.cpu_percent);
        case 1: return fmt_bytes(p.private_working_set_bytes);
        case 2: return fmt_rate_mb(p.disk_total_bytes_per_sec);
        case 3: return fmt_net_mbps(p.network_bytes_per_sec * 8.0);
        case 4: return fmt_percent(p.gpu_percent);
        default: return "--";
    }
}

std::string chart_top_left_label(int tab) {
    switch (tab) {
        case 0: return KTMT("CPU utilization");
        case 1: return KTMT("Memory usage (Private / Working set)");
        case 2: return KTMT("I/O throughput (Read / Write)");
        case 3: return KTMT("Network throughput (Receive / Send)");
        case 4: return KTMT("GPU utilization");
        default: return KTMT("CPU utilization");
    }
}

float compute_peak(const std::vector<float>& a, const std::vector<float>& b, float floor_val) {
    float peak = floor_val;
    for (float v : a) if (v > peak) peak = v;
    for (float v : b) if (v > peak) peak = v;
    return peak * 1.15f;
}

std::string chart_top_right_label(const UiAppState& state, const MonitoredProcessState& mp, int tab) {
    const size_t n = monitor_history_window_points(state);
    switch (tab) {
        case 0:
        case 4:
            return "100%";
        case 1: {
            auto priv = history_window(mp.mem_priv_history, n);
            auto ws = history_window(mp.mem_ws_history, n);
            return fmt_mb_peak(compute_peak(priv, ws, 64.0f));
        }
        case 2: {
            auto rd = history_window(mp.io_read_history, n);
            auto wr = history_window(mp.io_write_history, n);
            return fmt_kbps_peak(compute_peak(rd, wr, 100.0f));
        }
        case 3: {
            auto rx = history_window(mp.net_recv_history, n);
            auto tx = history_window(mp.net_send_history, n);
            return fmt_kbps_peak(compute_peak(rx, tx, 100.0f));
        }
        default:
            return "100%";
    }
}

void populate_monitor_inspect(const UiAppState& state, const MonitoredProcessState& mp, int tab, ChartInspectState& out) {
    out.sample_times_ms = mp.sample_times_ms;
    out.accent_rgb = tab_accent(tab);
    out.grid_cols = 10;
    out.grid_rows = 10;
    auto pct_fmt = [](float v) { return fmt_percent(static_cast<double>(v)); };
    auto mb_fmt  = [](float mb) { return fmt_bytes(static_cast<uint64_t>(std::max(0.0f, mb) * 1024.0f * 1024.0f)); };
    auto io_fmt  = [](float kbps) { return fmt_rate_mb(static_cast<double>(kbps) * 1024.0); };
    auto net_fmt = [](float kbps) { return fmt_net_mbps(static_cast<double>(kbps) * 1024.0 * 8.0); };

    switch (tab) {
        case 0:
            out.max_val = 100.0f;
            out.frozen_series.push_back({KTMT("CPU"), pad_window(mp.cpu_history, monitor_history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.5f, true, false, pct_fmt});
            break;
        case 1: {
            auto priv = pad_window(mp.mem_priv_history, monitor_history_window_points(state));
            auto ws   = pad_window(mp.mem_ws_history, monitor_history_window_points(state));
            out.max_val = compute_peak(priv, ws, 64.0f);
            out.frozen_series.push_back({KTMT("Memory"), std::move(priv), perf_metric_color(kPerfColorMem), 1.5f, true, false, mb_fmt});
            out.frozen_series.push_back({KTMT("Working set (memory)"), std::move(ws), 0xB85DD4, 1.25f, false, true, mb_fmt});
            break;
        }
        case 2: {
            auto rd = pad_window(mp.io_read_history, monitor_history_window_points(state));
            auto wr = pad_window(mp.io_write_history, monitor_history_window_points(state));
            out.max_val = compute_peak(rd, wr, 100.0f);
            out.frozen_series.push_back({KTMT("Read speed"), std::move(rd), perf_metric_color(kPerfColorDisk), 1.5f, true, false, io_fmt});
            out.frozen_series.push_back({KTMT("Write speed"), std::move(wr), 0x9BC53D, 1.25f, false, true, io_fmt});
            break;
        }
        case 3: {
            auto rx = pad_window(mp.net_recv_history, monitor_history_window_points(state));
            auto tx = pad_window(mp.net_send_history, monitor_history_window_points(state));
            out.max_val = compute_peak(rx, tx, 100.0f);
            out.frozen_series.push_back({KTMT("Receive"), std::move(rx), perf_metric_color(kPerfColorNet), 1.5f, true, false, net_fmt});
            out.frozen_series.push_back({KTMT("Send"), std::move(tx), 0xE89B3C, 1.25f, false, true, net_fmt});
            break;
        }
        case 4:
            out.max_val = 100.0f;
            out.frozen_series.push_back({KTMT("GPU"), pad_window(mp.gpu_history, monitor_history_window_points(state)), perf_metric_color(kPerfColorGpu), 1.5f, true, false, pct_fmt});
            break;
        default:
            break;
    }
}

void paint_monitor_chart(const UiAppState& state, const MonitoredProcessState& mp,
                         ktui::PaintContext& ctx, ktui::Vec2 sz) {
    if (sz.x < 8.0f || sz.y < 8.0f) return;
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Rect box = ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y);
    const int tab = mp.active_tab.get();
    const std::string cid = mp.page_id + ":" + std::to_string(tab);
    const bool inspect_match = state.chart_inspect.active && state.chart_inspect.chart_id == cid;

    if (inspect_match && state.chart_inspect.pinned) {
        chart_scroll_track_invalidate(cid.c_str());
        std::vector<WaveformSeries> frozen;
        frozen.reserve(state.chart_inspect.frozen_series.size());
        for (const auto& fs : state.chart_inspect.frozen_series) {
            frozen.push_back(WaveformSeries{fs.vals, fs.rgb, fs.stroke_w, fs.fill_area, fs.dashed});
        }
        draw_win11_waveform(ctx, box, frozen, state.chart_inspect.max_val,
                            state.chart_inspect.accent_rgb, theme.is_dark, 10, 10,
                            state.chart_inspect.frozen_phase);
        draw_chart_inspect_overlay(ctx, box, state.chart_inspect, theme.is_dark);
        return;
    }

    const uint32_t accent = tab_accent(tab);
    const float phase = state.chart_scroll_phase.get();
    std::vector<WaveformSeries> series;
    float max_val = 100.0f;

    switch (tab) {
        case 0:
            series.push_back({pad_window(mp.cpu_history, monitor_history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.5f, true, false});
            break;
        case 1: {
            auto priv = pad_window(mp.mem_priv_history, monitor_history_window_points(state));
            auto ws   = pad_window(mp.mem_ws_history, monitor_history_window_points(state));
            max_val = compute_peak(priv, ws, 64.0f);
            series.push_back({std::move(priv), perf_metric_color(kPerfColorMem), 1.5f, true, false});
            series.push_back({std::move(ws), 0xB85DD4, 1.25f, false, true});
            break;
        }
        case 2: {
            auto rd = pad_window(mp.io_read_history, monitor_history_window_points(state));
            auto wr = pad_window(mp.io_write_history, monitor_history_window_points(state));
            max_val = compute_peak(rd, wr, 100.0f);
            series.push_back({std::move(rd), perf_metric_color(kPerfColorDisk), 1.5f, true, false});
            series.push_back({std::move(wr), 0x9BC53D, 1.25f, false, true});
            break;
        }
        case 3: {
            auto rx = pad_window(mp.net_recv_history, monitor_history_window_points(state));
            auto tx = pad_window(mp.net_send_history, monitor_history_window_points(state));
            max_val = compute_peak(rx, tx, 100.0f);
            series.push_back({std::move(rx), perf_metric_color(kPerfColorNet), 1.5f, true, false});
            series.push_back({std::move(tx), 0xE89B3C, 1.25f, false, true});
            break;
        }
        case 4:
            series.push_back({pad_window(mp.gpu_history, monitor_history_window_points(state)), perf_metric_color(kPerfColorGpu), 1.5f, true, false});
            break;
        default:
            series.push_back({pad_window(mp.cpu_history, monitor_history_window_points(state)), perf_metric_color(kPerfColorCpu), 1.5f, true, false});
            break;
    }

    if (inspect_match) {
        // 悬停提示叠在同一画布上：禁用整像素平移搬移，否则旧提示像素会随波形一起被平移（拖影）
        chart_scroll_track_invalidate(cid.c_str());
    }
    draw_win11_waveform(ctx, box, series, max_val, accent, theme.is_dark, 10, 10, phase,
                        inspect_match ? nullptr : cid.c_str());

    if (inspect_match) {
        ChartInspectState preview = state.chart_inspect;
        preview.pinned = false;
        preview.chart_id = cid;
        preview.sub_index = -1;
        preview.frozen_phase = phase;
        preview.frozen_series.clear();
        preview.max_val = 100.0f;
        sync_inspect_timing(state, preview);
        populate_monitor_inspect(state, mp, tab, preview);
        draw_chart_inspect_overlay(ctx, box, preview, theme.is_dark);
    }
}

ktui::WidgetPtr make_kv_row(UiAppState& state,
                            const std::shared_ptr<MonitoredProcessState>& mp,
                            const std::string& label,
                            std::function<std::string(const ktm::ProcessInfo&)> getter) {
    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color muted_lbl = theme.is_dark
        ? ktui::Color{0.62f, 0.65f, 0.70f, 1.0f}
        : ktui::Color{0.42f, 0.44f, 0.48f, 1.0f};
    const ktui::Color val_col = theme.is_dark
        ? ktui::Color{0.93f, 0.94f, 0.96f, 1.0f}
        : ktui::Color{0.10f, 0.11f, 0.14f, 1.0f};

    std::string init_val = mp->has_sample ? getter(mp->latest) : "--";
    return ktui::VStack {
        ktui::Text(label).font_size(11.5f).color(muted_lbl),
        ktui::Text(init_val)
            .font_size(16.0f)
            .font_weight(ktui::FontWeight::SemiBold)
            .color(val_col)
            .tabular_nums(true)
            .bind(state.rev, [mp, getter](ktui::RenderText& t, uint64_t) {
                t.set_text(mp->has_sample ? getter(mp->latest) : "--");
            })
    }
    .spacing(2.0f)
    .align_items(ktui::AlignItems::FlexStart);
}

ktui::WidgetPtr build_detail_panel(UiAppState& state, const std::shared_ptr<MonitoredProcessState>& mp, int tab) {
    std::vector<ktui::WidgetPtr> cols;
    switch (tab) {
        case 0:
            cols.push_back(make_kv_row(state, mp, KTMT("Utilization"), [](const ktm::ProcessInfo& p) { return fmt_percent(p.cpu_percent); }));
            cols.push_back(make_kv_row(state, mp, KTMT("CPU time"), [](const ktm::ProcessInfo& p) { return fmt_cpu_time(p.cpu_time_100ns); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Threads"), [](const ktm::ProcessInfo& p) { return fmt_count(p.thread_count); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Handles"), [](const ktm::ProcessInfo& p) { return fmt_count(p.handle_count); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Base priority"), [](const ktm::ProcessInfo& p) { return std::to_string(p.base_priority); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Status"), [](const ktm::ProcessInfo& p) { return std::string(proc_status_label(p.status)); }));
            break;
        case 1:
            cols.push_back(make_kv_row(state, mp, KTMT("Memory (active private working set)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.private_working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Working set (memory)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Peak working set (memory)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.peak_working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Commit size"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.commit_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Paged pool"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.paged_pool_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Page faults"), [](const ktm::ProcessInfo& p) { return fmt_count(p.page_fault_count); }));
            break;
        case 2:
            cols.push_back(make_kv_row(state, mp, KTMT("Read speed"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_read_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Write speed"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_write_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Disk (total)"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_total_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O read bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_read_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O write bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_write_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O other bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_other_bytes); }));
            break;
        case 3:
            cols.push_back(make_kv_row(state, mp, KTMT("Receive"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_recv_bytes_per_sec * 8.0); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Send"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_send_bytes_per_sec * 8.0); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Total network"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_bytes_per_sec * 8.0); }));
            break;
        case 4:
            cols.push_back(make_kv_row(state, mp, KTMT("GPU"), [](const ktm::ProcessInfo& p) { return fmt_percent(p.gpu_percent); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Dedicated GPU memory"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.gpu_dedicated_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Shared GPU memory"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.gpu_shared_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("GPU engine"), [](const ktm::ProcessInfo& p) { return p.gpu_engine.empty() ? std::string("--") : p.gpu_engine; }));
            break;
        default:
            break;
    }

    std::vector<ktui::WidgetPtr> rows_vec;
    for (size_t i = 0; i < cols.size(); i += 3) {
        std::vector<ktui::WidgetPtr> row_vec;
        for (size_t j = 0; j < 3; ++j) {
            if (i + j < cols.size()) {
                row_vec.push_back(ktui::Expanded(std::move(cols[i + j])));
            } else {
                row_vec.push_back(ktui::Expanded(ktui::Box{}));
            }
        }
        rows_vec.push_back(
            ktui::HStack(std::move(row_vec))
                .spacing(24.0f)
                .align_items(ktui::AlignItems::FlexStart));
    }
    return ktui::VStack(std::move(rows_vec))
        .spacing(10.0f)
        .align_items(ktui::AlignItems::Stretch);
}

std::vector<ktui::DataGridColumn> columns_for_etw_view(int sec, int sub) {
    switch (sec) {
        case 1: // File I/O (total ~930px)
            if (sub == 0) {
                return {
                    ktui::DataGridColumn(KTMT("File path")).width(530.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Reads")).width(76.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Writes")).width(76.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Read bytes")).width(90.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Write bytes")).width(90.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Other")).width(68.0f).sortable(true).numeric(true)
                };
            }
            return {
                ktui::DataGridColumn(KTMT("Time")).width(96.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Operation")).width(120.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Size")).width(94.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("File path")).width(620.0f).sortable(true)
            };
        case 2: // Threads & Modules (total ~930px)
            if (sub == 0) {
                return {
                    ktui::DataGridColumn("TID").width(80.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("State")).width(86.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Base priority")).width(94.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Start address")).width(150.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Start symbol")).width(520.0f).sortable(true)
                };
            }
            return {
                ktui::DataGridColumn(KTMT("Module")).width(190.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Base address")).width(150.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Size")).width(90.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Path")).width(500.0f).sortable(true)
            };
        case 3: // Network & DNS (total ~930px)
            if (sub == 0) {
                return {
                    ktui::DataGridColumn(KTMT("Protocol")).width(68.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Local endpoint")).width(210.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Remote endpoint")).width(210.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Status")).width(110.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Send")).width(110.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Receive")).width(110.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Packets")).width(112.0f).sortable(true).numeric(true)
                };
            }
            return {
                ktui::DataGridColumn(KTMT("Time")).width(96.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Domain")).width(280.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Type")).width(74.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Result")).width(380.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(100.0f).sortable(true)
            };
        default:
            return {ktui::DataGridColumn(KTMT("Name")).width(200.0f)};
    }
}

std::string format_etw_summary(const MonitoredProcessState& mp, int sec, int sub) {
    const auto& s = mp.etw_snapshot;
    char buf[256]{};
    switch (sec) {
        case 1:
            std::snprintf(buf, sizeof(buf), "%s: %zu   ·   %s: %zu",
                          KTMT("Files"), s.file_aggs.size(), KTMT("Events"), s.file_events.size());
            return buf;
        case 2:
            std::snprintf(buf, sizeof(buf), "%s: %zu   ·   %s: %zu",
                          KTMT("Threads"), s.threads.size(), KTMT("Modules"), s.modules.size());
            return buf;
        case 3:
            std::snprintf(buf, sizeof(buf), "%s: %zu   ·   DNS: %zu",
                          KTMT("Flows"), s.net_flows.size(), s.dns_events.size());
            return buf;
        default:
            return "";
    }
}

void populate_etw_grid(const UiAppState& state,
                       const MonitoredProcessState& mp,
                       int sort_col,
                       ktui::DataGridSortDirection sort_dir,
                       std::vector<ktui::DataGridRow>& rows,
                       std::vector<std::string>& row_ids,
                       std::vector<std::string>& row_details) {
    rows.clear();
    row_ids.clear();
    row_details.clear();
    const auto& s = mp.etw_snapshot;
    const int sec = mp.main_section.get();
    const int sub = mp.sub_mode.get();
    const std::string filt = state.search_query.get();
    const bool anom = mp.only_anomalies.get();

    struct Entry {
        std::string id;
        std::vector<std::string> cells;
        std::vector<ktui::DataGridCellMeta> metas;
        std::string detail;
        uint64_t num_keys[7]{};
        bool is_num[7]{};
    };
    std::vector<Entry> entries;

    auto warn_meta = [](bool hot) -> ktui::DataGridCellMeta {
        return hot ? ktui::DataGridCellMeta{.heat = 0.75f} : ktui::DataGridCellMeta{};
    };

    switch (sec) {
        case 1:
            if (sub == 0) {
                for (const auto& f : s.file_aggs) {
                    if (!contains_icase(f.path, filt)) continue;
                    if (anom && f.write_ops == 0) continue;
                    Entry e;
                    e.id = f.path;
                    e.cells = {f.path, fmt_count(f.read_ops), fmt_count(f.write_ops),
                               fmt_bytes(f.read_bytes), fmt_bytes(f.write_bytes), fmt_count(f.other_ops)};
                    e.metas = {ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{},
                               warn_meta(f.write_ops > 0), ktui::DataGridCellMeta{},
                               warn_meta(f.write_bytes > 0), ktui::DataGridCellMeta{}};
                    e.detail = f.path;
                    e.num_keys[1] = f.read_ops;    e.is_num[1] = true;
                    e.num_keys[2] = f.write_ops;   e.is_num[2] = true;
                    e.num_keys[3] = f.read_bytes;  e.is_num[3] = true;
                    e.num_keys[4] = f.write_bytes; e.is_num[4] = true;
                    e.num_keys[5] = f.other_ops;   e.is_num[5] = true;
                    entries.push_back(std::move(e));
                }
            } else {
                for (size_t i = 0; i < s.file_events.size(); ++i) {
                    const auto& ev = s.file_events[i];
                    if (!contains_icase(ev.path, filt) && !contains_icase(ev.op, filt)) continue;
                    const bool is_wr = (ev.op.find("Write") != std::string::npos || ev.op.find("Delete") != std::string::npos);
                    if (anom && !is_wr) continue;
                    Entry e;
                    e.id = ev.time_str + "|" + ev.op + "|" + ev.path;
                    e.cells = {ev.time_str, ev.op, fmt_bytes(ev.size_bytes), ev.path};
                    e.metas = {ktui::DataGridCellMeta{}, warn_meta(is_wr), ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}};
                    e.detail = ev.op + "  (" + fmt_bytes(ev.size_bytes) + ")  —  " + ev.path;
                    e.num_keys[2] = ev.size_bytes; e.is_num[2] = true;
                    entries.push_back(std::move(e));
                }
            }
            break;

        case 2:
            if (sub == 0) {
                for (const auto& t : s.threads) {
                    if (!contains_icase(t.start_symbol, filt) && !contains_icase(std::to_string(t.tid), filt)) continue;
                    Entry e;
                    e.id = "th:" + std::to_string(t.tid);
                    e.cells = {std::to_string(t.tid), t.state, std::to_string(t.base_priority),
                               fmt_hex64(t.start_address), t.start_symbol};
                    e.metas = {ktui::DataGridCellMeta{}, warn_meta(t.state == "Exited"),
                               ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}};
                    e.detail = "TID " + std::to_string(t.tid) + " (" + t.state + ")  " +
                               fmt_hex64(t.start_address) + "  " + t.start_symbol;
                    e.num_keys[0] = t.tid; e.is_num[0] = true;
                    e.num_keys[2] = static_cast<uint64_t>(t.base_priority + 100); e.is_num[2] = true;
                    e.num_keys[3] = t.start_address; e.is_num[3] = true;
                    entries.push_back(std::move(e));
                }
            } else {
                for (const auto& m : s.modules) {
                    if (!contains_icase(m.name, filt) && !contains_icase(m.path, filt)) continue;
                    Entry e;
                    e.id = "mod:" + fmt_hex64(m.base_address);
                    e.cells = {m.name, fmt_hex64(m.base_address), fmt_bytes(m.size_bytes), m.path};
                    e.metas = {warn_meta(m.loaded_via_etw), ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}};
                    e.detail = m.name + " [" + fmt_hex64(m.base_address) + ", " + fmt_bytes(m.size_bytes) + "]  " + m.path;
                    e.num_keys[1] = m.base_address; e.is_num[1] = true;
                    e.num_keys[2] = m.size_bytes;   e.is_num[2] = true;
                    entries.push_back(std::move(e));
                }
            }
            break;

        case 3:
            if (sub == 0) {
                for (const auto& f : s.net_flows) {
                    if (!contains_icase(f.remote_endpoint, filt) &&
                        !contains_icase(f.local_endpoint, filt) &&
                        !contains_icase(f.state, filt)) continue;
                    Entry e;
                    e.id = f.protocol + "|" + f.local_endpoint + "|" + f.remote_endpoint;
                    e.cells = {f.protocol, f.local_endpoint, f.remote_endpoint, f.state,
                               fmt_bytes(f.send_bytes), fmt_bytes(f.recv_bytes), fmt_count(f.packet_count)};
                    e.metas = {ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{},
                               warn_meta(f.state == "ESTABLISHED"), ktui::DataGridCellMeta{},
                               ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}};
                    e.detail = f.protocol + "  " + f.local_endpoint + " -> " + f.remote_endpoint + "  [" + f.state + "]";
                    e.num_keys[4] = f.send_bytes;   e.is_num[4] = true;
                    e.num_keys[5] = f.recv_bytes;   e.is_num[5] = true;
                    e.num_keys[6] = f.packet_count; e.is_num[6] = true;
                    entries.push_back(std::move(e));
                }
            } else {
                for (size_t i = 0; i < s.dns_events.size(); ++i) {
                    const auto& d = s.dns_events[i];
                    if (!contains_icase(d.query_name, filt) && !contains_icase(d.result, filt)) continue;
                    if (anom && d.status == 0) continue;
                    Entry e;
                    e.id = d.time_str + "|" + d.query_name + "|" + d.query_type;
                    e.cells = {d.time_str, d.query_name, d.query_type, d.result, fmt_status_code(d.status)};
                    e.metas = {ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{}, ktui::DataGridCellMeta{},
                               ktui::DataGridCellMeta{}, warn_meta(d.status != 0)};
                    e.detail = d.query_name + " (" + d.query_type + ")  ->  " + d.result;
                    entries.push_back(std::move(e));
                }
            }
            break;

        default:
            break;
    }

    if (sort_col >= 0 && sort_col < 7 && sort_dir != ktui::DataGridSortDirection::None && !entries.empty()) {
        const bool asc = (sort_dir == ktui::DataGridSortDirection::Ascending);
        std::stable_sort(entries.begin(), entries.end(), [sort_col, asc](const Entry& a, const Entry& b) {
            if (static_cast<size_t>(sort_col) >= a.cells.size() || static_cast<size_t>(sort_col) >= b.cells.size()) {
                return false;
            }
            if (a.is_num[sort_col] && b.is_num[sort_col]) {
                const uint64_t va = a.num_keys[sort_col];
                const uint64_t vb = b.num_keys[sort_col];
                if (va != vb) return asc ? (va < vb) : (va > vb);
            } else {
                const std::string& sa = a.cells[static_cast<size_t>(sort_col)];
                const std::string& sb = b.cells[static_cast<size_t>(sort_col)];
                int cmp = 0;
                const size_t n = std::min(sa.size(), sb.size());
                for (size_t i = 0; i < n; ++i) {
                    unsigned char ca = static_cast<unsigned char>(sa[i]);
                    unsigned char cb = static_cast<unsigned char>(sb[i]);
                    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
                    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
                    if (ca != cb) { cmp = (ca < cb) ? -1 : 1; break; }
                }
                if (cmp == 0 && sa.size() != sb.size()) cmp = (sa.size() < sb.size()) ? -1 : 1;
                if (cmp != 0) return asc ? (cmp < 0) : (cmp > 0);
            }
            return a.id < b.id;
        });
    }

    rows.reserve(entries.size());
    row_ids.reserve(entries.size());
    row_details.reserve(entries.size());
    for (auto& e : entries) {
        ktui::DataGridRow r(std::move(e.cells));
        r.id(e.id);
        if (!e.metas.empty()) {
            r.cell_meta(std::move(e.metas));
        }
        rows.push_back(std::move(r));
        row_ids.push_back(std::move(e.id));
        row_details.push_back(std::move(e.detail));
    }
}

} // namespace

bool is_process_monitored(const UiAppState& state, uint32_t pid) noexcept {
    auto mp = find_monitored(state, pid);
    if (!mp || !state.snapshot) return mp != nullptr;
    const auto* proc = SnapshotQuery::find_process_by_pid(*state.snapshot, pid);
    return proc && matches_instance(*mp, *proc);
}

void start_monitoring_process(UiAppState& state, uint32_t pid, uint64_t created) {
    const auto snap = state.snapshot;
    if (!snap || pid == 0 || created == 0) return;
    const auto* proc = SnapshotQuery::find_process_by_pid(*snap, pid);
    if (!proc || proc->create_time_100ns != created) return;
    if (auto existing = find_monitored(state, pid)) {
        if (is_process_monitored(state, pid)) {
            state.nav_selected.set(existing->page_id);
            return;
        }
        stop_monitoring_process(state, pid);
    }

    auto mp = std::make_shared<MonitoredProcessState>();
    mp->pid = pid;
    mp->page_id = "mon:" + std::to_string(pid);
    mp->display_name = "PID " + std::to_string(pid);
    mp->etw_monitor = std::make_shared<ktm::ProcessEtwMonitor>(pid);
    std::weak_ptr<MonitoredProcessState> weak_mp = mp;
    std::weak_ptr<UiAppState> weak_st = state.weak_from_this();
    mp->etw_monitor->set_data_ready_callback([weak_st, weak_mp]() {
        auto st = weak_st.lock();
        auto m = weak_mp.lock();
        if (!st || !m) return;
        st->post_to_ui([st, m]() {
            if (!st->in_tray_background && m->etw_monitor) {
                m->etw_snapshot = m->etw_monitor->snapshot();
                st->rev.set(st->rev.get() + 1);
            }
        });
    });
    mp->etw_snapshot = mp->etw_monitor->snapshot();

    mp->display_name = !proc->display_name.empty() ? proc->display_name : proc->name;
    mp->image_path = proc->image_path;
    if (!proc->package_full_name.empty()) {
        auto pkg_img = state.engine.icon_cache().get_icon_for_package(
            proc->package_full_name, proc->image_path, proc->aumid);
        if (pkg_img && pkg_img->valid()) {
            const uint64_t pkg_hash = std::hash<std::string>{}(proc->package_full_name + "|" + proc->aumid);
            mp->icon = CachedRowIcon{pkg_hash ? pkg_hash : 1ULL, pkg_img};
            mp->header_icon = mp->icon;
        }
    }
    record_sample(*mp, *proc, snap->timestamp_ms);
    if (!mp->icon.image) {
        mp->icon = resolve_row_icon_sized(state.engine.icon_cache(), mp->image_path, 32);
    }
    if (!mp->header_icon.image) {
        mp->header_icon = resolve_row_icon_sized(state.engine.icon_cache(), mp->image_path, 64);
    }

    state.monitored_procs.push_back(mp);
    state.monitored_procs_rev.set(state.monitored_procs_rev.get() + 1);
    state.nav_selected.set(mp->page_id);
}

void stop_monitoring_process(UiAppState& state, uint32_t pid) {
    const std::string target_id = "mon:" + std::to_string(pid);
    auto& list = state.monitored_procs;
    const auto old_size = list.size();
    list.erase(
        std::remove_if(list.begin(), list.end(), [pid](const std::shared_ptr<MonitoredProcessState>& mp) {
            if (!mp) return true;
            if (mp->pid == pid) {
                if (mp->etw_monitor) {
                    mp->etw_monitor->set_data_ready_callback(nullptr);
                    mp->etw_monitor->set_enabled_mask(ktm::EtwCat_None);
                }
                return true;
            }
            return false;
        }),
        list.end());

    if (list.size() != old_size) {
        if (state.chart_inspect.active && state.chart_inspect.chart_id.rfind(target_id + ":", 0) == 0) {
            clear_chart_inspect(state);
        }
        if (state.nav_selected.get() == target_id) {
            state.nav_selected.set(kNavVisibilitySpecs[first_visible_nav_page_idx(state)].id);
        }
        state.monitored_procs_rev.set(state.monitored_procs_rev.get() + 1);
    }
}

void update_monitored_processes(UiAppState& state, const ktm::SnapshotPtr& snap) {
    if (!snap || state.monitored_procs.empty()) return;

    bool any_removed = false;
    const std::string cur_nav = state.nav_selected.get();
    bool cur_nav_removed = false;

    for (auto it = state.monitored_procs.begin(); it != state.monitored_procs.end();) {
        auto& mp = *it;
        if (!mp) {
            it = state.monitored_procs.erase(it);
            any_removed = true;
            continue;
        }
        const auto* proc = ktm::SnapshotQuery::find_process_by_pid(*snap, mp->pid);
        if (!proc || !matches_instance(*mp, *proc)) {
            if (state.chart_inspect.active && state.chart_inspect.chart_id.rfind(mp->page_id + ":", 0) == 0) {
                clear_chart_inspect(state);
            }
            if (mp->etw_monitor) {
                mp->etw_monitor->set_data_ready_callback(nullptr);
                mp->etw_monitor->set_enabled_mask(ktm::EtwCat_None);
            }
            if (cur_nav == mp->page_id) {
                cur_nav_removed = true;
            }
            it = state.monitored_procs.erase(it);
            any_removed = true;
            continue;
        }
        record_sample(*mp, *proc, snap->timestamp_ms);
        if (mp->etw_monitor && cur_nav == mp->page_id && mp->main_section.get() != 0) {
            if (mp->main_section.get() == 2 || mp->main_section.get() == 3) {
                mp->etw_monitor->refresh_threads_and_modules();
            }
            mp->etw_snapshot = mp->etw_monitor->snapshot();
        }
        ++it;
    }

    if (any_removed) {
        if (cur_nav_removed) {
            state.nav_selected.set(kNavVisibilitySpecs[first_visible_nav_page_idx(state)].id);
        }
        state.monitored_procs_rev.set(state.monitored_procs_rev.get() + 1);
    }
}

ktui::WidgetPtr build_process_monitor_page(UiAppState& state, uint32_t pid) {
    auto mp = find_monitored(state, pid);
    if (!mp) {
        return ktui::VStack {
            ktui::Text(KTMT("The monitored process has exited."))
                .font_size(15.0f)
        }
        .padding(24.0f);
    }

    const auto& theme = ktui::ThemeContext::current();
    const ktui::Color muted_lbl = theme.is_dark
        ? ktui::Color{0.62f, 0.65f, 0.70f, 1.0f}
        : ktui::Color{0.42f, 0.44f, 0.48f, 1.0f};
    const ktui::Color card_border = theme.is_dark
        ? ktui::Color{1.0f, 1.0f, 1.0f, 0.09f}
        : ktui::Color{0.0f, 0.0f, 0.0f, 0.09f};
    const ktui::Color accent_col = hex_color(perf_metric_color(kPerfColorCpu));

    // Row 1: Clean single-line header (24x24 icon + Name + PID + minimal close icon)
    std::string pid_text = "PID " + std::to_string(mp->pid);
    auto header = ktui::HStack {
        ktui::Canvas([icon = mp->header_icon.image ? mp->header_icon : mp->icon](ktui::PaintContext& ctx, ktui::Vec2 sz) {
            if (icon.image && icon.image->valid()) {
                const float dim = std::min(sz.x, sz.y);
                ctx.draw_direct_image(icon.cache_key, ktui::Rect::from_xywh(0.0f, 0.0f, dim, dim),
                                      icon.image->width, icon.image->height, icon.image->pixels.data());
            }
        }).width(24.0f).height(24.0f),
        ktui::Text(mp->display_name).font_size(16.0f).font_weight(ktui::FontWeight::SemiBold),
        ktui::Text(pid_text).font_size(12.0f).color(muted_lbl).tabular_nums(true),
        ktui::Visibility {
            ktui::Text("·  " + std::string(KTMT("Paused")))
                .font_size(11.5f)
                .color(hex_color(perf_metric_color(kPerfColorNet)))
        }
        .visible(mp->etw_paused.get() && mp->main_section.get() != 0)
        .bind(mp->etw_paused, [mp](ktui::RenderVisibility& v, bool p) {
            v.set_visible(p && mp->main_section.get() != 0);
        })
        .bind(mp->main_section, [mp](ktui::RenderVisibility& v, int sec) {
            v.set_visible(mp->etw_paused.get() && sec != 0);
        }),
        ktui::Visibility {
            ktui::Text("")
                .font_size(11.5f)
                .color(hex_color(perf_metric_color(kPerfColorNet)))
                .bind(state.rev, [mp](ktui::RenderText& t, uint64_t) {
                    t.set_text(mp->etw_snapshot.status_message);
                })
        }
        .visible(!mp->etw_snapshot.status_message.empty() && mp->main_section.get() != 0)
        .bind(state.rev, [mp](ktui::RenderVisibility& v, uint64_t) {
            v.set_visible(!mp->etw_snapshot.status_message.empty() && mp->main_section.get() != 0);
        })
        .bind(mp->main_section, [mp](ktui::RenderVisibility& v, int sec) {
            v.set_visible(!mp->etw_snapshot.status_message.empty() && sec != 0);
        }),
        ktui::Spacer(),
        ktui::Box {
            ktui::Text("×").font_size(16.0f).color(muted_lbl)
        }
        .width(28.0f)
        .height(28.0f)
        .alignment(ktui::Alignment::center())
        .corner_radius(4.0f)
        .pointer_reveal(true)
        .on_click([&state, pid]() {
            stop_monitoring_process(state, pid);
        })
    }
    .spacing(8.0f)
    .align_items(ktui::AlignItems::Center);

    // Row 2: Borderless Win11 Pivot tabs (left) + inline sub-tabs & live count (right)
    auto make_pivot_tab = [&state, mp, muted_lbl, accent_col](int sec_idx, const std::string& label) -> ktui::WidgetPtr {
        return ktui::Box {
            ktui::VStack {
                ktui::Text(label)
                    .font_size(12.5f)
                    .font_weight(ktui::FontWeight::Medium)
                    .bind(mp->main_section, [sec_idx, muted_lbl](ktui::RenderText& t, int cur) {
                        const auto& th = ktui::ThemeContext::current();
                        t.set_color(cur == sec_idx ? th.colors.text_primary : muted_lbl);
                    }),
                ktui::Box{}
                    .height(2.0f)
                    .corner_radius(1.0f)
                    .bind(mp->main_section, [sec_idx, accent_col](ktui::RenderDecoratedBox& b, int cur) {
                        b.set_background_color(cur == sec_idx ? accent_col : ktui::Color::transparent());
                    })
            }
            .spacing(4.0f)
            .align_items(ktui::AlignItems::Stretch)
        }
        .padding(4.0f, 8.0f)
        .corner_radius(4.0f)
        .pointer_reveal(true)
        .on_click([&state, mp, sec_idx]() {
            clear_chart_inspect(state);
            mp->sub_mode.set(0);
            mp->selected_detail.set("");
            mp->main_section.set(sec_idx);
            sync_etw_mask(*mp);
            state.rev.set(state.rev.get() + 1);
        });
    };

    auto make_sub_tab = [&state, mp, muted_lbl](int sub_idx, const std::string& label) -> ktui::WidgetPtr {
        return ktui::Box {
            ktui::Text(label)
                .font_size(11.5f)
                .bind(mp->sub_mode, [sub_idx, muted_lbl](ktui::RenderText& t, int cur) {
                    const auto& th = ktui::ThemeContext::current();
                    t.set_color(cur == sub_idx ? th.colors.text_primary : muted_lbl);
                    t.set_font_weight(cur == sub_idx ? ktui::FontWeight::SemiBold : ktui::FontWeight::Regular);
                })
        }
        .padding(3.0f, 7.0f)
        .corner_radius(4.0f)
        .pointer_reveal(true)
        .on_click([&state, mp, sub_idx]() {
            mp->sub_mode.set(sub_idx);
            mp->selected_detail.set("");
            state.rev.set(state.rev.get() + 1);
        });
    };

    auto sub_switcher = ktui::HStack {
        ktui::Visibility {
            ktui::HStack {
                make_sub_tab(0, KTMT("Aggregated")),
                make_sub_tab(1, KTMT("Live stream"))
            }.spacing(2.0f).align_items(ktui::AlignItems::Center)
        }.visible(false).bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) {
            v.set_visible(sec == 1);
        }),
        ktui::Visibility {
            ktui::HStack {
                make_sub_tab(0, KTMT("Threads")),
                make_sub_tab(1, KTMT("Modules (DLL)"))
            }.spacing(2.0f).align_items(ktui::AlignItems::Center)
        }.visible(false).bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) {
            v.set_visible(sec == 2);
        }),
        ktui::Visibility {
            ktui::HStack {
                make_sub_tab(0, KTMT("Network flows")),
                make_sub_tab(1, KTMT("DNS queries"))
            }.spacing(2.0f).align_items(ktui::AlignItems::Center)
        }.visible(false).bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) {
            v.set_visible(sec == 3);
        })
    }.align_items(ktui::AlignItems::Center);

    auto section_bar = ktui::HStack {
        make_pivot_tab(0, KTMT("Performance")),
        make_pivot_tab(1, KTMT("File I/O")),
        make_pivot_tab(2, KTMT("Threads & Modules")),
        make_pivot_tab(3, KTMT("Network & DNS")),
        ktui::Spacer(),
        ktui::Visibility {
            ktui::HStack {
                std::move(sub_switcher),
                ktui::Text("·").font_size(11.5f).color(muted_lbl),
                ktui::Text("")
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(state.rev, [mp](ktui::RenderText& t, uint64_t) {
                        t.set_text(format_etw_summary(*mp, mp->main_section.get(), mp->sub_mode.get()));
                    })
                    .bind(mp->main_section, [mp](ktui::RenderText& t, int sec) {
                        t.set_text(format_etw_summary(*mp, sec, mp->sub_mode.get()));
                    })
                    .bind(mp->sub_mode, [mp](ktui::RenderText& t, int sub) {
                        t.set_text(format_etw_summary(*mp, mp->main_section.get(), sub));
                    })
            }
            .spacing(6.0f)
            .align_items(ktui::AlignItems::Center)
        }
        .visible(mp->main_section.get() != 0)
        .bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) { v.set_visible(sec != 0); })
    }
    .spacing(4.0f)
    .align_items(ktui::AlignItems::Center);

    // ===== Section 0: 5-metric Performance charts =====
    auto make_tab_card = [&state, mp, muted_lbl, card_border](int tab_idx, const std::string& title) -> ktui::WidgetPtr {
        const uint32_t accent = tab_accent(tab_idx);
        auto card = ktui::Box {
            ktui::HStack {
                ktui::Box{}
                    .width(4.0f)
                    .height(26.0f)
                    .corner_radius(2.0f)
                    .background_color(hex_color(accent)),
                ktui::VStack {
                    ktui::Text(title).font_size(12.0f).font_weight(ktui::FontWeight::SemiBold),
                    ktui::Text(tab_summary_value(*mp, tab_idx))
                        .font_size(12.0f)
                        .color(muted_lbl)
                        .tabular_nums(true)
                        .bind(state.rev, [mp, tab_idx](ktui::RenderText& t, uint64_t) {
                            t.set_text(tab_summary_value(*mp, tab_idx));
                        })
                }
                .spacing(1.0f)
                .align_items(ktui::AlignItems::FlexStart)
            }
            .spacing(8.0f)
            .align_items(ktui::AlignItems::Center)
        }
        .padding(7.0f, 10.0f)
        .corner_radius(6.0f)
        .border_width(1.0f)
        .border_color(card_border)
        .pointer_reveal(true)
        .bind(mp->active_tab, [tab_idx, accent, card_border](ktui::RenderDecoratedBox& b, int cur) {
            const bool dark = ktui::ThemeContext::current().is_dark;
            if (cur == tab_idx) {
                b.set_background_color(dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                            : ktui::Color{0.0f, 0.0f, 0.0f, 0.05f});
                b.set_border_color(hex_color(accent, 0.75f));
            } else {
                b.set_background_color(ktui::Color::transparent());
                b.set_border_color(card_border);
            }
        })
        .on_click([&state, mp, tab_idx]() {
            clear_chart_inspect(state);
            mp->active_tab.set(tab_idx);
        });
        return ktui::Expanded(std::move(card));
    };

    auto perf_section = ktui::Visibility {
        ktui::VStack {
            ktui::HStack {
                make_tab_card(0, KTMT("CPU")),
                make_tab_card(1, KTMT("Memory")),
                make_tab_card(2, KTMT("I/O")),
                make_tab_card(3, KTMT("Network")),
                make_tab_card(4, KTMT("GPU"))
            }
            .spacing(8.0f)
            .align_items(ktui::AlignItems::Stretch),
            ktui::Expanded {
                ktui::VStack {
                    ktui::HStack {
                        ktui::Text(chart_top_left_label(mp->active_tab.get()))
                            .font_size(11.5f)
                            .color(muted_lbl)
                            .bind(mp->active_tab, [](ktui::RenderText& t, int tab) {
                                t.set_text(chart_top_left_label(tab));
                            }),
                        ktui::Spacer(),
                        ktui::Text(chart_top_right_label(state, *mp, mp->active_tab.get()))
                            .font_size(11.5f)
                            .color(muted_lbl)
                            .tabular_nums(true)
                            .bind(mp->active_tab, [&state, mp](ktui::RenderText& t, int tab) {
                                t.set_text(chart_top_right_label(state, *mp, tab));
                            })
                            .bind(state.rev, [&state, mp](ktui::RenderText& t, uint64_t) {
                                t.set_text(chart_top_right_label(state, *mp, mp->active_tab.get()));
                            })
                    }.align_items(ktui::AlignItems::Center),
                    ktui::Expanded {
                        ktui::ContextMenuArea {
                            ktui::Canvas([&state, mp](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                                paint_monitor_chart(state, *mp, ctx, sz);
                            })
                        .height(-1.0f)
                        .corner_radius(0.0f)
                        .border_width(0.0f)
                        .background_color(ktui::Color::transparent())
                        .border_color(ktui::Color::transparent())
                        .bind(state.chart_scroll_phase, [&state, last_bucket = std::make_shared<int>(-1)](ktui::RenderCanvas& c, float phase) {
                            const float w = std::max(1.0f, c.size().x - 2.0f);
                            const float denom = std::max(1.0f, static_cast<float>(monitor_history_window_points(state) - 2));
                            const int bucket = static_cast<int>(std::lround(phase * (w / denom) * 2.0f));
                            if (*last_bucket == bucket) return;
                            *last_bucket = bucket;
                            c.mark_needs_paint();
                        })
                        .bind(state.rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
                        .bind(mp->active_tab, [](ktui::RenderCanvas& c, int) { c.mark_needs_paint(); })
                        .bind(state.chart_inspect_rev, [](ktui::RenderCanvas& c, uint64_t) { c.mark_needs_paint(); })
                        .on_pointer_down([&state, mp](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
                            state.last_chart_pointer_ts = std::chrono::steady_clock::now();
                            if (ev.button == ktui::PointerButton::Secondary) {
                                clear_chart_inspect(state);
                                return;
                            }
                            if (ev.button == ktui::PointerButton::Primary) {
                                const int tab = mp->active_tab.get();
                                const std::string cid = mp->page_id + ":" + std::to_string(tab);
                                begin_or_update_chart_inspect(
                                    state, cid, ev.local_position, sz,
                                    [&state, mp, tab](ChartInspectState& out) { populate_monitor_inspect(state, *mp, tab, out); },
                                    -1, true);
                            }
                        })
                        .on_pointer_hover([&state, mp](const ktui::PointerEvent& ev, ktui::Vec2 sz) {
                            if (state.chart_inspect.active && state.chart_inspect.pinned) return;
                            const int tab = mp->active_tab.get();
                            const std::string cid = mp->page_id + ":" + std::to_string(tab);
                            begin_or_update_chart_inspect(
                                state, cid, ev.local_position, sz,
                                [&state, mp, tab](ChartInspectState& out) { populate_monitor_inspect(state, *mp, tab, out); },
                                -1, false);
                        })
                        .on_pointer_exit([&state, mp]() {
                            const int tab = mp->active_tab.get();
                            const std::string cid = mp->page_id + ":" + std::to_string(tab);
                            if (state.chart_inspect.active && state.chart_inspect.chart_id == cid &&
                                !state.chart_inspect.pinned) {
                                clear_chart_inspect(state);
                            }
                        })
                        }
                        .items_builder([&state]() -> std::vector<ktui::MenuFlyoutItem> {
                            return { make_time_span_submenu(state, state.monitor_time_span_sec, 1800) };
                        }),
                    },
                    make_time_axis_row(state, mp->page_id, mp)
                }
                .spacing(4.0f)
                .align_items(ktui::AlignItems::Stretch)
            },
            ktui::VStack {
                ktui::Visibility { build_detail_panel(state, mp, 0) }
                    .visible(mp->active_tab.get() == 0)
                    .bind(mp->active_tab, [](ktui::RenderVisibility& v, int tab) { v.set_visible(tab == 0); }),
                ktui::Visibility { build_detail_panel(state, mp, 1) }
                    .visible(mp->active_tab.get() == 1)
                    .bind(mp->active_tab, [](ktui::RenderVisibility& v, int tab) { v.set_visible(tab == 1); }),
                ktui::Visibility { build_detail_panel(state, mp, 2) }
                    .visible(mp->active_tab.get() == 2)
                    .bind(mp->active_tab, [](ktui::RenderVisibility& v, int tab) { v.set_visible(tab == 2); }),
                ktui::Visibility { build_detail_panel(state, mp, 3) }
                    .visible(mp->active_tab.get() == 3)
                    .bind(mp->active_tab, [](ktui::RenderVisibility& v, int tab) { v.set_visible(tab == 3); }),
                ktui::Visibility { build_detail_panel(state, mp, 4) }
                    .visible(mp->active_tab.get() == 4)
                    .bind(mp->active_tab, [](ktui::RenderVisibility& v, int tab) { v.set_visible(tab == 4); })
            }
            .padding(4.0f, 0.0f)
            .align_items(ktui::AlignItems::Stretch)
        }
        .spacing(10.0f)
        .align_items(ktui::AlignItems::Stretch)
    }
    .visible(mp->main_section.get() == 0)
    .bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) { v.set_visible(sec == 0); });

    // ===== Section 1..3: Clean ETW DataGrid (context-menu driven, stable sort & selection) =====
    auto row_ids = std::make_shared<std::vector<std::string>>();
    auto row_details = std::make_shared<std::vector<std::string>>();
    auto selected_row_id = std::make_shared<std::string>();
    auto last_col_sig = std::make_shared<int>(-1);
    auto last_data_seq = std::make_shared<uint64_t>(UINT64_MAX);
    auto last_filter_sig = std::make_shared<std::string>();
    auto last_sort_sig = std::make_shared<int>(-999);
    auto etw_has_rows = std::make_shared<ktui::State<bool>>(false);

    auto refresh_etw_grid = [&state, mp, row_ids, row_details, selected_row_id, etw_has_rows,
                             last_col_sig, last_data_seq, last_filter_sig, last_sort_sig](ktui::RenderDataGrid& grid) {
        const int sig = mp->main_section.get() * 10 + mp->sub_mode.get();
        if (*last_col_sig != sig) {
            *last_col_sig = sig;
            *last_data_seq = UINT64_MAX;
            selected_row_id->clear();
            grid.set_sort_state(-1, ktui::DataGridSortDirection::None);
            grid.set_columns(columns_for_etw_view(mp->main_section.get(), mp->sub_mode.get()));
        }
        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const int sort_sig = scol * 8 + static_cast<int>(sdir);
        const std::string fsig = state.search_query.get() + (mp->only_anomalies.get() ? "|1" : "|0");
        if (*last_data_seq == mp->etw_snapshot.data_seq &&
            *last_filter_sig == fsig &&
            *last_sort_sig == sort_sig) {
            return;
        }
        *last_data_seq = mp->etw_snapshot.data_seq;
        *last_filter_sig = fsig;
        *last_sort_sig = sort_sig;

        std::vector<ktui::DataGridRow> rows;
        populate_etw_grid(state, *mp, scol, sdir, rows, *row_ids, *row_details);
        etw_has_rows->set(!rows.empty());
        grid.set_tree_rows(std::move(rows));

        if (!selected_row_id->empty()) {
            if (grid.select_row_by_id(*selected_row_id, false)) {
                for (size_t i = 0; i < row_ids->size(); ++i) {
                    if ((*row_ids)[i] == *selected_row_id && i < row_details->size()) {
                        mp->selected_detail.set((*row_details)[i]);
                        break;
                    }
                }
            }
        }
    };

    auto etw_grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns(columns_for_etw_view(1, 0))
        .row_height(21.0f)
        .tabular_nums(true)
        .on_row_selected([mp, row_ids, row_details, selected_row_id](size_t idx) {
            if (idx < row_ids->size()) {
                *selected_row_id = (*row_ids)[idx];
            }
            if (idx < row_details->size()) {
                mp->selected_detail.set((*row_details)[idx]);
            }
        })
        .context_menu_builder([&state, mp, row_ids, row_details, selected_row_id](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            std::string row_txt = mp->selected_detail.get();
            if (ev.grid && ev.orig_row >= 0 &&
                static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                if (!rid.empty()) {
                    for (size_t i = 0; i < row_ids->size() && i < row_details->size(); ++i) {
                        if ((*row_ids)[i] == rid) {
                            row_txt = (*row_details)[i];
                            mp->selected_detail.set(row_txt);
                            *selected_row_id = rid;
                            break;
                        }
                    }
                }
            } else if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < row_details->size()) {
                row_txt = (*row_details)[static_cast<size_t>(ev.vis_row)];
                mp->selected_detail.set(row_txt);
                if (static_cast<size_t>(ev.vis_row) < row_ids->size()) {
                    *selected_row_id = (*row_ids)[static_cast<size_t>(ev.vis_row)];
                }
            }
            const bool paused = mp->etw_paused.get();
            const bool anom = mp->only_anomalies.get();
            return {
                ktui::MenuFlyoutItem(KTMT("Copy"))
                    .svg(menu_icons::kCopy)
                    .disabled(row_txt.empty())
                    .on_click([row_txt]() { copy_text_to_clipboard(row_txt); }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Writes / Anomalies"))
                    .is_checkable(true)
                    .checked(anom)
                    .on_click([&state, mp]() {
                        mp->only_anomalies.set(!mp->only_anomalies.get());
                        state.rev.set(state.rev.get() + 1);
                    }),
                ktui::MenuFlyoutItem(paused ? KTMT("Resume") : KTMT("Pause"))
                    .svg(paused ? menu_icons::kPlay : menu_icons::kPause)
                    .on_click([mp]() {
                        const bool next = !mp->etw_paused.get();
                        mp->etw_paused.set(next);
                        if (mp->etw_monitor) mp->etw_monitor->set_paused(next);
                    }),
                ktui::MenuFlyoutItem(KTMT("Clear"))
                    .svg(menu_icons::kTrash)
                    .on_click([&state, mp]() {
                        if (mp->etw_monitor) {
                            mp->etw_monitor->clear();
                            mp->etw_snapshot = mp->etw_monitor->snapshot();
                        }
                        mp->selected_detail.set("");
                        state.rev.set(state.rev.get() + 1);
                    }),
                ktui::MenuFlyoutItem::separator(),
                make_time_span_submenu(state, state.monitor_time_span_sec, 1800),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Close monitoring"))
                    .svg(menu_icons::kClose)
                    .on_click([&state, pid = mp->pid]() {
                        stop_monitoring_process(state, pid);
                    })
            };
        })
        .bind(state.rev, [refresh_etw_grid, mp](ktui::RenderDataGrid& g, uint64_t) {
            if (mp->main_section.get() != 0) refresh_etw_grid(g);
        })
        .bind(state.search_query, [refresh_etw_grid, mp](ktui::RenderDataGrid& g, const std::string&) {
            if (mp->main_section.get() != 0) refresh_etw_grid(g);
        })
        .bind(mp->main_section, [refresh_etw_grid, mp](ktui::RenderDataGrid& g, int sec) {
            if (sec != 0) refresh_etw_grid(g);
        })
        .bind(mp->sub_mode, [refresh_etw_grid, mp](ktui::RenderDataGrid& g, int) {
            if (mp->main_section.get() != 0) refresh_etw_grid(g);
        })
        .bind(mp->only_anomalies, [refresh_etw_grid, mp](ktui::RenderDataGrid& g, bool) {
            if (mp->main_section.get() != 0) refresh_etw_grid(g);
        });

    auto etw_section = ktui::Visibility {
        ktui::VStack {
            ktui::Visibility {
                ktui::InfoBar(KTMT("Kernel ETW events (File I/O, Thread/Module, Network) require Administrator privileges."))
                    .title(KTMT("Permission notice"))
                    .severity(ktui::InfoBarSeverity::Warning)
                    .action_text(KTMT("Elevate now"))
                    .is_closable(false)
                    .on_action([&state]() { relaunch_self_as_admin(state); })
            }
            .visible(false)
            .bind(state.rev, [mp](ktui::RenderVisibility& v, uint64_t) {
                v.set_visible(mp->etw_snapshot.requires_elevation);
            })
            .bind(mp->main_section, [mp](ktui::RenderVisibility& v, int) {
                v.set_visible(mp->etw_snapshot.requires_elevation);
            }),

            ktui::Expanded {
                ktui::ZStack {
                    std::move(etw_grid),
                    ktui::Visibility {
                        ktui::Box {
                            ktui::VStack {
                                ktui::Visibility {
                                    ktui::ProgressRing()
                                        .indeterminate(true)
                                        .size(26.0f)
                                        .stroke_width(2.5f)
                                }
                                .visible(true)
                                .bind(state.rev, [&state, mp](ktui::RenderVisibility& v, uint64_t) {
                                    const bool has_err = mp->etw_snapshot.requires_elevation || !mp->etw_snapshot.status_message.empty();
                                    v.set_visible(state.search_query.get().empty() && !mp->etw_paused.get() && !has_err);
                                })
                                .bind(state.search_query, [mp](ktui::RenderVisibility& v, const std::string& q) {
                                    const bool has_err = mp->etw_snapshot.requires_elevation || !mp->etw_snapshot.status_message.empty();
                                    v.set_visible(q.empty() && !mp->etw_paused.get() && !has_err);
                                })
                                .bind(mp->etw_paused, [&state, mp](ktui::RenderVisibility& v, bool p) {
                                    const bool has_err = mp->etw_snapshot.requires_elevation || !mp->etw_snapshot.status_message.empty();
                                    v.set_visible(state.search_query.get().empty() && !p && !has_err);
                                }),
                                ktui::Text(KTMT("Starting real-time ETW trace..."))
                                    .font_size(12.5f)
                                    .color(muted_lbl)
                                    .bind(state.rev, [&state, mp](ktui::RenderText& t, uint64_t) {
                                        if (!state.search_query.get().empty()) {
                                            t.set_text(KTMT("No matching items"));
                                        } else if (mp->etw_snapshot.requires_elevation) {
                                            t.set_text(KTMT("Administrator privileges required for ETW trace"));
                                        } else if (!mp->etw_snapshot.status_message.empty()) {
                                            t.set_text(mp->etw_snapshot.status_message);
                                        } else if (mp->etw_paused.get()) {
                                            t.set_text(KTMT("Capture paused"));
                                        } else if (mp->etw_snapshot.initializing) {
                                            t.set_text(KTMT("Starting real-time ETW trace..."));
                                        } else if (mp->main_section.get() == 1) {
                                            t.set_text(KTMT("Listening for file I/O activity from this process..."));
                                        } else if (mp->main_section.get() == 2) {
                                            t.set_text(KTMT("Loading threads and modules..."));
                                        } else {
                                            t.set_text(KTMT("Listening for network & DNS activity..."));
                                        }
                                    })
                                    .bind(mp->main_section, [&state, mp](ktui::RenderText& t, int sec) {
                                        if (!state.search_query.get().empty()) {
                                            t.set_text(KTMT("No matching items"));
                                        } else if (mp->etw_snapshot.requires_elevation) {
                                            t.set_text(KTMT("Administrator privileges required for ETW trace"));
                                        } else if (!mp->etw_snapshot.status_message.empty()) {
                                            t.set_text(mp->etw_snapshot.status_message);
                                        } else if (mp->etw_snapshot.initializing) {
                                            t.set_text(KTMT("Starting real-time ETW trace..."));
                                        } else if (sec == 1) {
                                            t.set_text(KTMT("Listening for file I/O activity from this process..."));
                                        } else if (sec == 2) {
                                            t.set_text(KTMT("Loading threads and modules..."));
                                        } else {
                                            t.set_text(KTMT("Listening for network & DNS activity..."));
                                        }
                                    })
                            }
                            .spacing(10.0f)
                            .align_items(ktui::AlignItems::Center)
                        }
                        .alignment(ktui::Alignment::center())
                    }
                    .visible(!etw_has_rows->get())
                    .bind(*etw_has_rows, [](ktui::RenderVisibility& v, bool has_r) {
                        v.set_visible(!has_r);
                    })
                }.fit(ktui::StackFit::Expand)
            },

            ktui::Visibility {
                ktui::Box {
                    ktui::Text("")
                        .font_size(11.5f)
                        .color(muted_lbl)
                        .bind(mp->selected_detail, [](ktui::RenderText& t, const std::string& d) {
                            t.set_text(d);
                        })
                }
                .padding(4.0f, 6.0f)
                .pointer_reveal(true)
                .on_click([mp]() {
                    copy_text_to_clipboard(mp->selected_detail.get());
                })
            }
            .visible(false)
            .bind(mp->selected_detail, [](ktui::RenderVisibility& v, const std::string& d) {
                v.set_visible(!d.empty());
            })
        }
        .spacing(4.0f)
        .align_items(ktui::AlignItems::Stretch)
    }
    .visible(mp->main_section.get() != 0)
    .bind(mp->main_section, [](ktui::RenderVisibility& v, int sec) { v.set_visible(sec != 0); });

    return ktui::Box {
        ktui::VStack {
            std::move(header),
            std::move(section_bar),
            ktui::Expanded {
                ktui::ZStack {
                    std::move(perf_section),
                    std::move(etw_section)
                }.fit(ktui::StackFit::Expand)
            }
        }
        .spacing(8.0f)
        .padding(12.0f, 16.0f)
        .align_items(ktui::AlignItems::Stretch)
    }
    .background_color(ktui::Color::transparent())
    .on_click([&state]() {
        const auto now = std::chrono::steady_clock::now();
        const auto chart_dt = std::chrono::duration_cast<std::chrono::milliseconds>(now - state.last_chart_pointer_ts).count();
        if (chart_dt >= 0 && chart_dt <= 80) return;
        if (state.chart_inspect.active) {
            clear_chart_inspect(state);
        }
    });
}

} // namespace ktm::ui
