#include "test_harness.hpp"
#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/config.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <memory>
#include <utility>

using namespace ktm;
using namespace ktm::ui;

namespace {

void test_settings_and_navigation() {
    wchar_t dir[MAX_PATH]{}, file[MAX_PATH]{};
    const auto n = ::GetTempPathW(MAX_PATH, dir);
    const bool created = n && n < MAX_PATH && ::GetTempFileNameW(dir, L"ktm", 0, file);
    KTM_EXPECT_TRUE(created);
    if (!created) return;
    auto st = std::make_shared<UiAppState>();
    st->config_path = win::wide_to_utf8(file);
    if (!st->config_path.empty()) {
        st->language_idx.set(9);
        st->nav_selected.set("services");
        st->last_real_nav_id = "services";
        st->default_page_idx.set(6);
        set_nav_item_visibility(*st, 6, false);
        KTM_EXPECT_EQ(st->nav_selected.get(), "processes");
        KTM_EXPECT_EQ(st->last_real_nav_id, "processes");
        KTM_EXPECT_EQ(st->default_page_idx.get(), 0);
        auto cfg = AppConfig::load(st->config_path);
        KTM_EXPECT_EQ(cfg.language_idx, 9);
        cfg.default_page = "services";
        cfg.app_history_reset_time_ft = 123456;
        KTM_EXPECT_TRUE(AppConfig::save(cfg, st->config_path));
        st->language_idx.set(0);
        load_ui_config(*st);
        KTM_EXPECT_EQ(st->language_idx.get(), 9);
        st->config_read_only = true;
        st->language_idx.set(1);
        save_ui_config(*st);
        KTM_EXPECT_EQ(AppConfig::load(st->config_path).language_idx, 9);
        KTM_EXPECT_EQ(st->nav_selected.get(), "processes");
        KTM_EXPECT_EQ(st->engine.app_history_reset_time_ft(), 123456u);
        for (int i = 1; i < kNavPageCount; ++i) st->nav_page_visible[i].set(false);
        set_nav_item_visibility(*st, 0, false);
        KTM_EXPECT_TRUE(st->nav_page_visible[0].get());
    } else {
        KTM_EXPECT_TRUE(false);
    }
    ::DeleteFileW(file);
}

void test_monitor_instance() {
    for (const auto* replacement : {"A.exe", "B.exe"}) {
        auto st = std::make_shared<UiAppState>();
        st->nav_page_visible[0].set(false);
        auto mp = std::make_shared<MonitoredProcessState>();
        mp->pid = 5252;
        mp->page_id = "mon:5252";
        st->nav_selected.set(mp->page_id);
        st->monitored_procs.push_back(mp);
        auto snap = std::make_shared<SystemSnapshot>();
        ProcessInfo p{};
        p.name = "A.exe";
        p.pid = mp->pid;
        p.create_time_100ns = 500;
        snap->processes = {p};
        st->snapshot = snap;
        for (uint64_t t : {1000, 1500}) {
            snap->timestamp_ms = t;
            update_monitored_processes(*st, snap);
        }
        KTM_EXPECT_TRUE(is_process_monitored(*st, mp->pid));
        KTM_EXPECT_EQ(mp->cpu_history.size(), 2u);
        snap->processes.front().name = replacement;
        snap->processes.front().create_time_100ns = 700;
        KTM_EXPECT_FALSE(is_process_monitored(*st, mp->pid));
        update_monitored_processes(*st, snap);
        KTM_EXPECT_TRUE(st->monitored_procs.empty());
        KTM_EXPECT_EQ(st->nav_selected.get(), "performance");
        KTM_EXPECT_EQ(mp->cpu_history.size(), 2u);
        KTM_EXPECT_EQ(mp->latest.create_time_100ns, 500u);
        st->nav_selected.set(mp->page_id);
        st->monitored_procs.push_back(mp);
        stop_monitoring_process(*st, mp->pid);
        KTM_EXPECT_EQ(st->nav_selected.get(), "performance");
    }
}

void test_monitor_missing_identity() {
    auto st = std::make_shared<UiAppState>();
    st->config_read_only = true;
    auto snap = std::make_shared<SystemSnapshot>();
    ProcessInfo p{};
    p.pid = 3999999999u;
    p.name = "instance.exe";
    snap->processes = {p};
    st->snapshot = snap;
    // A default creation time cannot identify an instance, even if both snapshots agree.
    std::vector<ktui::MenuFlyoutItem> unknown;
    append_proc_inspect_items(unknown, *st, p.pid);
    KTM_EXPECT_EQ(unknown.size(), 1u); // Only the inspector remains available.
    start_monitoring_process(*st, p.pid, 0);
    KTM_EXPECT_TRUE(st->monitored_procs.empty());

    auto mp = std::make_shared<MonitoredProcessState>();
    mp->pid = p.pid;
    st->monitored_procs.push_back(mp);
    update_monitored_processes(*st, snap);
    KTM_EXPECT_TRUE(st->monitored_procs.empty());
    KTM_EXPECT_FALSE(mp->has_sample);
}

void test_monitor_menu_identity() {
    auto st = std::make_shared<UiAppState>();
    st->config_read_only = true;
    auto snap = std::make_shared<SystemSnapshot>();
    ProcessInfo p{};
    p.pid = 3999999999u;
    p.name = "instance.exe";
    p.create_time_100ns = 100;
    snap->processes = {p};
    st->snapshot = snap;
    std::vector<ktui::MenuFlyoutItem> menu;
    append_proc_inspect_items(menu, *st, p.pid);
    KTM_EXPECT_EQ(menu.size(), 2u);
    if (menu.size() != 2) return;

    st->snapshot = std::make_shared<SystemSnapshot>();
    menu.front().on_click()();
    KTM_EXPECT_TRUE(st->monitored_procs.empty());
    auto replacement = std::make_shared<SystemSnapshot>();
    p.create_time_100ns = 200;
    replacement->processes = {p};
    st->snapshot = replacement;
    menu.front().on_click()();
    KTM_EXPECT_TRUE(st->monitored_procs.empty());

    std::vector<ktui::MenuFlyoutItem> current;
    append_proc_inspect_items(current, *st, p.pid);
    if (current.size() != 2) { KTM_EXPECT_TRUE(false); return; }
    current.front().on_click()();
    KTM_EXPECT_TRUE(is_process_monitored(*st, p.pid));
    st->nav_selected.set("performance");
    menu.front().on_click()();
    KTM_EXPECT_EQ(st->nav_selected.get(), "performance");
    current.front().on_click()();
    KTM_EXPECT_EQ(st->monitored_procs.size(), 1u);
    KTM_EXPECT_EQ(st->nav_selected.get(), "mon:3999999999");
    stop_monitoring_process(*st, p.pid);
}

void test_menu_icon_symmetry() {
    // Supersample the 15 DIP menu slot to distinguish path offsets from pixel rounding.
    constexpr int size = 90;
    kernetile::RendererConfig cfg;
    cfg.width = cfg.height = size;
    cfg.force_cpu_fallback = true;
    auto renderer = kernetile::KerneTileRenderer::create(cfg);
    KTM_EXPECT_TRUE(renderer != nullptr);
    if (!renderer) return;

    auto symmetric = [&](const char* path, auto transform) {
        renderer->begin_frame();
        ktui::PaintContext ctx(renderer.get(), 6.0f, false);
        const auto slot = ktui::Rect::from_xywh(0, 0, 15, 15);
        ctx.draw_rect(slot, {0, 0, 0, 1});
        ktui::SvgEngine::draw_svg_path(ctx, path, 24, 24, slot, {1, 1, 1, 1});
        renderer->end_frame();
        std::vector<uint8_t> pixels(size * size * 4);
        renderer->render_to_rgba8(pixels.data());
        auto ink = [&](int x, int y) { return pixels[4 * (y * size + x)]; };
        int total = 0, difference = 0;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const auto [u, v] = transform(x, y);
                total += ink(x, y);
                difference += std::abs(ink(x, y) - ink(u, v));
            }
        }
        // Allow small antialiasing differences along the edges, but reject blank masks.
        return total > 0 && difference < 0.05 * total;
    };
    constexpr int last = size - 1;
    KTM_EXPECT_TRUE(symmetric(menu_icons::kWaitChain, [](int x, int y) { return std::pair{last - x, y}; }));
    KTM_EXPECT_TRUE(symmetric(menu_icons::kDisconnect, [](int x, int y) { return std::pair{last - x, last - y}; }));
    KTM_EXPECT_TRUE(symmetric(menu_icons::kPlay, [](int x, int y) { return std::pair{x, last - y}; }));
    KTM_EXPECT_TRUE(symmetric(menu_icons::kViewMode, [](int x, int y) { return std::pair{last - y, x}; }));
}

void test_chart_timing() {
    auto st = std::make_shared<UiAppState>();
    ChartInspectState chart;
    chart.norm_x = 0.0f;
    for (int speed : {0, 1, 2}) {
        st->update_speed_idx.set(speed);
        sync_inspect_timing(*st, chart);
        KTM_EXPECT_EQ(chart_seconds_at(chart, 0.0f), 29 << speed);
        KTM_EXPECT_EQ(chart_seconds_at(chart, 1.0f), 0);
    }
    auto sample = std::make_shared<SystemSnapshot>();
    for (uint64_t t : {1000, 1500, 2500, 4500, 4600}) sample->sample_times_ms.push(t);
    st->snapshot = sample;
    st->update_speed_idx.set(3);
    sync_inspect_timing(*st, chart);
    KTM_EXPECT_TRUE(chart.data_paused);
    KTM_EXPECT_EQ(chart_seconds_ago(chart, 4), 4);
    KTM_EXPECT_EQ(chart_seconds_ago(chart, 2), 2);
    KTM_EXPECT_EQ(chart_seconds_ago(chart, 1), 0);
    const auto pinned = chart;
    sample->sample_times_ms.push(9600);
    st->update_speed_idx.set(0);
    sync_inspect_timing(*st, chart);
    KTM_EXPECT_EQ(chart_seconds_ago(chart, 1), 5);
    KTM_EXPECT_EQ(chart_seconds_ago(pinned, 1), 0);

    chart.sample_times_ms.clear();
    for (int i = 0; i < 60; ++i) chart.sample_times_ms.push(i == 0 ? 1000 : 31000 + i * 1000);
    for (float phase : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        chart.frozen_phase = phase;
        KTM_EXPECT_EQ(chart_seconds_at(chart, 0.0f), phase > 0.5f ? 89 : 58);
        KTM_EXPECT_EQ(chart_seconds_at(chart, 1.0f), phase > 0.5f ? 1 : 0);
    }
    const auto frozen = chart;
    chart.frozen_phase = 0.0f;
    chart.sample_times_ms.push(91000);
    KTM_EXPECT_EQ(chart_seconds_at(chart, 0.0f), 58);
    KTM_EXPECT_EQ(chart_seconds_at(frozen, 0.0f), 89);
    KTM_EXPECT_EQ(chart_seconds_at(frozen, 1.0f), 1);
}

void test_time_span_and_duration_format() {
    auto st = std::make_shared<UiAppState>();
    KTM_EXPECT_EQ(st->chart_time_span_sec.get(), 60);
    KTM_EXPECT_EQ(st->monitor_time_span_sec.get(), 60);

    st->update_speed_idx.set(1); // Normal = 1s
    KTM_EXPECT_EQ(history_window_points(*st), 60u);
    st->chart_time_span_sec.set(900);
    st->update_speed_idx.set(0); // High = 0.5s
    KTM_EXPECT_EQ(history_window_points(*st), 1800u);
    st->monitor_time_span_sec.set(1800);
    KTM_EXPECT_EQ(monitor_history_window_points(*st), 3600u);

    // Verify duration formatting in English
    ktm::i18n::set_language(ktm::i18n::Language::English);
    KTM_EXPECT_EQ(format_duration_short(45), std::string("45 seconds"));
    KTM_EXPECT_EQ(format_duration_short(60), std::string("1 minute"));
    KTM_EXPECT_EQ(format_duration_short(900), std::string("15 minutes"));
    KTM_EXPECT_EQ(format_duration_short(125), std::string("2 m 5 s"));
    KTM_EXPECT_EQ(format_duration_ago(0), std::string("Now"));
    KTM_EXPECT_EQ(format_duration_ago(30), std::string("30 s ago"));
    KTM_EXPECT_EQ(format_duration_ago(300), std::string("5 min ago"));
    KTM_EXPECT_EQ(format_duration_ago(125), std::string("2 m 5 s ago"));
}
} // namespace

int main() {
    ktm::test::run_test("SettingsAndNavigation", test_settings_and_navigation);
    ktm::test::run_test("MonitorInstance", test_monitor_instance);
    ktm::test::run_test("MonitorMissingIdentity", test_monitor_missing_identity);
    ktm::test::run_test("MonitorMenuIdentity", test_monitor_menu_identity);
    ktm::test::run_test("MenuIconSymmetry", test_menu_icon_symmetry);
    ktm::test::run_test("ChartTiming", test_chart_timing);
    ktm::test::run_test("TimeSpanAndDurationFormat", test_time_span_and_duration_format);
    return ktm::test::summarize_tests();
}
