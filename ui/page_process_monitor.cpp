#include "ui_state.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace ktm::ui {

namespace {

constexpr size_t kMaxHistoryPoints = 60;

void push_history(std::vector<float>& hist, float val) {
    if (!std::isfinite(val) || val < 0.0f) val = 0.0f;
    if (hist.size() >= kMaxHistoryPoints) {
        hist.erase(hist.begin(), hist.begin() + static_cast<ptrdiff_t>(hist.size() - kMaxHistoryPoints + 1));
    }
    hist.push_back(val);
}

std::vector<float> pad_60(const std::vector<float>& src) {
    if (src.size() >= kMaxHistoryPoints) {
        return std::vector<float>(src.end() - static_cast<ptrdiff_t>(kMaxHistoryPoints), src.end());
    }
    std::vector<float> out(kMaxHistoryPoints - src.size(), 0.0f);
    out.insert(out.end(), src.begin(), src.end());
    return out;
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

void record_sample(MonitoredProcessState& mp, const ktm::ProcessInfo& p) {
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

std::string fmt_count(uint64_t n) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(n));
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

uint32_t tab_accent(int tab) noexcept {
    switch (tab) {
        case 0: return kPerfCpuColor;
        case 1: return kPerfMemColor;
        case 2: return kPerfDiskColor;
        case 3: return kPerfNetColor;
        case 4: return kPerfGpuColor;
        default: return kPerfCpuColor;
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

std::string chart_top_right_label(const MonitoredProcessState& mp, int tab) {
    switch (tab) {
        case 0:
        case 4:
            return "100%";
        case 1: {
            float peak = compute_peak(mp.mem_priv_history, mp.mem_ws_history, 64.0f);
            return fmt_mb_peak(peak);
        }
        case 2: {
            float peak = compute_peak(mp.io_read_history, mp.io_write_history, 100.0f);
            return fmt_kbps_peak(peak);
        }
        case 3: {
            float peak = compute_peak(mp.net_recv_history, mp.net_send_history, 100.0f);
            return fmt_kbps_peak(peak);
        }
        default:
            return "100%";
    }
}

void populate_monitor_inspect(const MonitoredProcessState& mp, int tab, ChartInspectState& out) {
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
            out.frozen_series.push_back({KTMT("CPU"), pad_60(mp.cpu_history), kPerfCpuColor, 1.5f, true, false, pct_fmt});
            break;
        case 1: {
            auto priv = pad_60(mp.mem_priv_history);
            auto ws   = pad_60(mp.mem_ws_history);
            out.max_val = compute_peak(priv, ws, 64.0f);
            out.frozen_series.push_back({KTMT("Memory"), std::move(priv), kPerfMemColor, 1.5f, true, false, mb_fmt});
            out.frozen_series.push_back({KTMT("Working set (memory)"), std::move(ws), 0xB85DD4, 1.25f, false, true, mb_fmt});
            break;
        }
        case 2: {
            auto rd = pad_60(mp.io_read_history);
            auto wr = pad_60(mp.io_write_history);
            out.max_val = compute_peak(rd, wr, 100.0f);
            out.frozen_series.push_back({KTMT("Read speed"), std::move(rd), kPerfDiskColor, 1.5f, true, false, io_fmt});
            out.frozen_series.push_back({KTMT("Write speed"), std::move(wr), 0x9BC53D, 1.25f, false, true, io_fmt});
            break;
        }
        case 3: {
            auto rx = pad_60(mp.net_recv_history);
            auto tx = pad_60(mp.net_send_history);
            out.max_val = compute_peak(rx, tx, 100.0f);
            out.frozen_series.push_back({KTMT("Receive"), std::move(rx), kPerfNetColor, 1.5f, true, false, net_fmt});
            out.frozen_series.push_back({KTMT("Send"), std::move(tx), 0xE89B3C, 1.25f, false, true, net_fmt});
            break;
        }
        case 4:
            out.max_val = 100.0f;
            out.frozen_series.push_back({KTMT("GPU"), pad_60(mp.gpu_history), kPerfGpuColor, 1.5f, true, false, pct_fmt});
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

    if (state.chart_inspect.active && state.chart_inspect.chart_id == cid) {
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
            series.push_back({pad_60(mp.cpu_history), kPerfCpuColor, 1.5f, true, false});
            max_val = 100.0f;
            break;
        case 1: {
            auto priv = pad_60(mp.mem_priv_history);
            auto ws   = pad_60(mp.mem_ws_history);
            max_val = compute_peak(priv, ws, 64.0f);
            series.push_back({std::move(priv), kPerfMemColor, 1.5f, true, false});
            series.push_back({std::move(ws), 0xB85DD4, 1.25f, false, true});
            break;
        }
        case 2: {
            auto rd = pad_60(mp.io_read_history);
            auto wr = pad_60(mp.io_write_history);
            max_val = compute_peak(rd, wr, 100.0f);
            series.push_back({std::move(rd), kPerfDiskColor, 1.5f, true, false});
            series.push_back({std::move(wr), 0x9BC53D, 1.25f, false, true});
            break;
        }
        case 3: {
            auto rx = pad_60(mp.net_recv_history);
            auto tx = pad_60(mp.net_send_history);
            max_val = compute_peak(rx, tx, 100.0f);
            series.push_back({std::move(rx), kPerfNetColor, 1.5f, true, false});
            series.push_back({std::move(tx), 0xE89B3C, 1.25f, false, true});
            break;
        }
        case 4:
            series.push_back({pad_60(mp.gpu_history), kPerfGpuColor, 1.5f, true, false});
            max_val = 100.0f;
            break;
        default:
            series.push_back({pad_60(mp.cpu_history), kPerfCpuColor, 1.5f, true, false});
            break;
    }

    draw_win11_waveform(ctx, box, series, max_val, accent, theme.is_dark, 10, 10, phase);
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
            .font_size(17.0f)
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
        case 0: // CPU
            cols.push_back(make_kv_row(state, mp, KTMT("Utilization"), [](const ktm::ProcessInfo& p) { return fmt_percent(p.cpu_percent); }));
            cols.push_back(make_kv_row(state, mp, KTMT("CPU time"), [](const ktm::ProcessInfo& p) { return fmt_cpu_time(p.cpu_time_100ns); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Threads"), [](const ktm::ProcessInfo& p) { return fmt_count(p.thread_count); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Handles"), [](const ktm::ProcessInfo& p) { return fmt_count(p.handle_count); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Base priority"), [](const ktm::ProcessInfo& p) { return std::to_string(p.base_priority); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Status"), [](const ktm::ProcessInfo& p) { return std::string(proc_status_label(p.status)); }));
            break;
        case 1: // Memory
            cols.push_back(make_kv_row(state, mp, KTMT("Memory (active private working set)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.private_working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Working set (memory)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Peak working set (memory)"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.peak_working_set_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Commit size"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.commit_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Paged pool"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.paged_pool_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Page faults"), [](const ktm::ProcessInfo& p) { return fmt_count(p.page_fault_count); }));
            break;
        case 2: // IO
            cols.push_back(make_kv_row(state, mp, KTMT("Read speed"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_read_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Write speed"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_write_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Disk (total)"), [](const ktm::ProcessInfo& p) { return fmt_rate_mb(p.disk_total_bytes_per_sec); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O read bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_read_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O write bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_write_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("I/O other bytes"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.io_other_bytes); }));
            break;
        case 3: // Network
            cols.push_back(make_kv_row(state, mp, KTMT("Receive"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_recv_bytes_per_sec * 8.0); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Send"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_send_bytes_per_sec * 8.0); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Total network"), [](const ktm::ProcessInfo& p) { return fmt_net_mbps(p.network_bytes_per_sec * 8.0); }));
            break;
        case 4: // GPU
            cols.push_back(make_kv_row(state, mp, KTMT("GPU"), [](const ktm::ProcessInfo& p) { return fmt_percent(p.gpu_percent); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Dedicated GPU memory"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.gpu_dedicated_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("Shared GPU memory"), [](const ktm::ProcessInfo& p) { return fmt_bytes(p.gpu_shared_bytes); }));
            cols.push_back(make_kv_row(state, mp, KTMT("GPU engine"), [](const ktm::ProcessInfo& p) { return p.gpu_engine.empty() ? std::string("--") : p.gpu_engine; }));
            break;
        default:
            break;
    }

    // Wrap into rows of 3 items each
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
        .spacing(12.0f)
        .align_items(ktui::AlignItems::Stretch);
}

} // namespace

bool is_process_monitored(const UiAppState& state, uint32_t pid) noexcept {
    return find_monitored(state, pid) != nullptr;
}

void start_monitoring_process(UiAppState& state, uint32_t pid) {
    if (pid == 0) return;
    if (auto existing = find_monitored(state, pid)) {
        state.nav_selected.set(existing->page_id);
        return;
    }

    auto mp = std::make_shared<MonitoredProcessState>();
    mp->pid = pid;
    mp->page_id = "mon:" + std::to_string(pid);
    mp->display_name = "PID " + std::to_string(pid);

    if (state.snapshot) {
        if (const auto* proc = ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid)) {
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
            record_sample(*mp, *proc);
        }
    }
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
            return !mp || mp->pid == pid;
        }),
        list.end());

    if (list.size() != old_size) {
        if (state.chart_inspect.active && state.chart_inspect.chart_id.rfind(target_id + ":", 0) == 0) {
            clear_chart_inspect(state);
        }
        if (state.nav_selected.get() == target_id) {
            state.nav_selected.set("processes");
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
        if (!proc) {
            if (cur_nav == mp->page_id) {
                cur_nav_removed = true;
            }
            it = state.monitored_procs.erase(it);
            any_removed = true;
            continue;
        }
        record_sample(*mp, *proc);
        ++it;
    }

    if (any_removed) {
        if (cur_nav_removed) {
            state.nav_selected.set("processes");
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
        ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
        : ktui::Color{0.0f, 0.0f, 0.0f, 0.08f};

    auto make_tab_card = [&state, mp, muted_lbl, card_border](int tab_idx, const std::string& title) -> ktui::WidgetPtr {
        const uint32_t accent = tab_accent(tab_idx);
        auto card = ktui::Box {
                ktui::HStack {
                    ktui::Box{}
                        .width(4.0f)
                        .height(28.0f)
                        .corner_radius(2.0f)
                        .background_color(hex_color(accent)),
                    ktui::VStack {
                        ktui::Text(title).font_size(12.5f).font_weight(ktui::FontWeight::SemiBold),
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
                .spacing(10.0f)
                .align_items(ktui::AlignItems::Center)
            }
            .padding(8.0f, 12.0f)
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

    // Header: Icon + Name + PID + Close monitoring button at top-right
    std::string sub_text = "PID " + std::to_string(mp->pid);
    if (!mp->image_path.empty()) {
        sub_text += "  ·  " + mp->image_path;
    }

    auto header = ktui::HStack {
        ktui::Canvas([icon = mp->header_icon.image ? mp->header_icon : mp->icon](ktui::PaintContext& ctx, ktui::Vec2 sz) {
            if (icon.image && icon.image->valid()) {
                const float dim = std::min(sz.x, sz.y);
                ctx.draw_image(icon.cache_key, ktui::Rect::from_xywh(0.0f, 0.0f, dim, dim),
                               icon.image->width, icon.image->height, icon.image->pixels.data());
            }
        }).width(32.0f).height(32.0f),
        ktui::Expanded {
            ktui::VStack {
                ktui::Text(mp->display_name).font_size(20.0f).font_weight(ktui::FontWeight::SemiBold),
                ktui::Text(sub_text).font_size(12.0f).color(muted_lbl)
            }
            .spacing(2.0f)
            .align_items(ktui::AlignItems::FlexStart)
        },
        ktui::Button(KTMT("Close monitoring"))
            .on_click([&state, pid]() {
                stop_monitoring_process(state, pid);
            })
    }
    .spacing(12.0f)
    .align_items(ktui::AlignItems::Center);

    // 5 Metric tabs: CPU | Memory | IO | Network | GPU
    auto tabs_row = ktui::HStack {
        make_tab_card(0, KTMT("CPU")),
        make_tab_card(1, KTMT("Memory")),
        make_tab_card(2, KTMT("I/O")),
        make_tab_card(3, KTMT("Network")),
        make_tab_card(4, KTMT("GPU"))
    }
    .spacing(8.0f)
    .align_items(ktui::AlignItems::Stretch);

    // Main live waveform chart
    auto chart_section = ktui::Expanded {
        ktui::VStack {
            ktui::HStack {
                ktui::Text(chart_top_left_label(mp->active_tab.get()))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .bind(mp->active_tab, [](ktui::RenderText& t, int tab) {
                        t.set_text(chart_top_left_label(tab));
                    }),
                ktui::Spacer(),
                ktui::Text(chart_top_right_label(*mp, mp->active_tab.get()))
                    .font_size(11.5f)
                    .color(muted_lbl)
                    .tabular_nums(true)
                    .bind(mp->active_tab, [mp](ktui::RenderText& t, int tab) {
                        t.set_text(chart_top_right_label(*mp, tab));
                    })
                    .bind(state.rev, [mp](ktui::RenderText& t, uint64_t) {
                        t.set_text(chart_top_right_label(*mp, mp->active_tab.get()));
                    })
            }.align_items(ktui::AlignItems::Center),
            ktui::Expanded {
                ktui::Canvas([&state, mp](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                    paint_monitor_chart(state, *mp, ctx, sz);
                })
                .height(-1.0f)
                .corner_radius(0.0f)
                .border_width(0.0f)
                .background_color(ktui::Color::transparent())
                .border_color(ktui::Color::transparent())
                .bind(state.chart_scroll_phase, [](ktui::RenderCanvas& c, float) { c.mark_needs_paint(); })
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
                            [mp, tab](ChartInspectState& out) { populate_monitor_inspect(*mp, tab, out); });
                    }
                })
            },
            ktui::HStack {
                ktui::Text(KTMT("60 seconds")).font_size(11.0f).color(muted_lbl),
                ktui::Spacer(),
                ktui::Text("0").font_size(11.0f).color(muted_lbl)
            }.align_items(ktui::AlignItems::Center)
        }
        .spacing(4.0f)
        .align_items(ktui::AlignItems::Stretch)
    };

    // Bottom detail panels (one per tab, switched via Visibility)
    auto detail_section = ktui::VStack {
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
    .padding(8.0f, 0.0f)
    .align_items(ktui::AlignItems::Stretch);

    return ktui::Box {
        ktui::VStack {
            std::move(header),
            std::move(tabs_row),
            std::move(chart_section),
            std::move(detail_section)
        }
        .spacing(14.0f)
        .padding(18.0f, 22.0f)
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
