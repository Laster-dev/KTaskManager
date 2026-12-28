#include "test_harness.hpp"
#include "ui_state.hpp"
#include "ktm/config.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>
#include <memory>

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

void test_chart_timing() {
    auto st = std::make_shared<UiAppState>();
    ChartInspectState chart;
    chart.norm_x = 0.0f;
    sync_inspect_sample_index(chart, 0.0f);
    const int left = 59 - chart.sample_index;
    KTM_EXPECT_EQ(left, 58);
    for (int speed : {0, 1, 2}) {
        st->update_speed_idx.set(speed);
        sync_inspect_timing(*st, chart);
        KTM_EXPECT_EQ(chart_seconds_ago(chart, left), 29 << speed);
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
}
} // namespace

int main() {
    ktm::test::run_test("SettingsAndNavigation", test_settings_and_navigation);
    ktm::test::run_test("MonitorInstance", test_monitor_instance);
    ktm::test::run_test("ChartTiming", test_chart_timing);
    return ktm::test::summarize_tests();
}
