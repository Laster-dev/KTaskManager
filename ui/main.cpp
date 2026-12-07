#include "ui_state.hpp"

#include "ktm/elevated_privilege_launcher.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <objbase.h>

namespace {

ktm::SampleMask mask_for_page(const std::string& page_id) noexcept {
    if (page_id == "processes")   return ktm::SampleMask::Processes;
    if (page_id == "performance") return ktm::SampleMask::Performance | ktm::SampleMask::Processes;
    if (page_id == "app_history") return ktm::SampleMask::AppHistory | ktm::SampleMask::Processes;
    if (page_id == "startup")     return ktm::SampleMask::Startup;
    if (page_id == "users")       return ktm::SampleMask::Users | ktm::SampleMask::Processes;
    if (page_id == "details")     return ktm::SampleMask::Processes;
    if (page_id == "services")    return ktm::SampleMask::Services;
    if (page_id == "connections") return ktm::SampleMask::Connections | ktm::SampleMask::Processes;
    return ktm::SampleMask::Processes;
}

} // namespace

int main(int argc, char** argv) {
    // Elevated SYSTEM / TrustedInstaller relay: this process was started by the
    // CMSTPLUA launcher at Administrator level. Handle it before any UI/COM work.
    if (ktm::ElevatedPrivilegeLauncher::handle_elevated_helper(argc, argv)) {
        return 0;
    }

    bool smoke_pages = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--smoke-pages") == 0) {
            smoke_pages = true;
        }
    }

    const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    // Route Administrator / SYSTEM / TrustedInstaller launches through the
    // ICMLuaUtil based launcher so low-privilege sessions can elevate silently.
    ktm::ElevatedPrivilegeLauncher::install();

    ktui::Application app;

    ktui::WindowDesc desc;
    desc.title = "任务管理器";
    desc.size = {1200.0f, 780.0f};
    desc.min_size = {840.0f, 560.0f};
    desc.custom_titlebar = true;

    auto win = app.create_window(desc);
    if (!win) {
        return 1;
    }

    win->titlebar().set_icon_text("❖");
    win->titlebar().set_height(46.0f);
    win->set_backdrop(ktui::WindowBackdrop::Mica);

    auto state = std::make_shared<ktm::ui::UiAppState>();
    state->app = &app;
    state->window = win.get();

    // Native Windows 11 Task Manager style centered search box in the tall titlebar
    win->set_titlebar_center_widget(
        ktui::TextBox()
            .placeholder("键入要搜索的名称、发布者或 PID")
            .bind_two_way(state->search_query)
    );

    // Subscribe to background engine ticks and marshal safely onto KTUI UI thread
    // Do NOT block window creation with synchronous SampleMask::All — show window instantly!
    auto on_perf_page = std::make_shared<std::atomic<bool>>(false);
    uint64_t sub_token = state->engine.subscribe([state, &app](const ktm::SnapshotPtr& snap) {
        app.dispatcher().post_task([state, snap]() {
            state->snapshot = snap;
            state->last_sample_time = std::chrono::steady_clock::now();
            state->chart_scroll_phase.set(0.0f);
            state->rev.set(state->rev.get() + 1);
        });
    });

    // Handle tab switches cleanly (action items use NavigationViewItem::selects_on_invoked(false) + on_click)
    state->nav_selected.subscribe([state, on_perf_page](const std::string& page_id) {
        state->last_real_nav_id = page_id;
        on_perf_page->store(page_id == "performance", std::memory_order_relaxed);
        state->engine.set_active_mask(mask_for_page(page_id));
    });

    auto plus_icon_painter = [](ktui::PaintContext& ctx, ktui::Rect r, ktui::Color c) {
        const float cx = (r.min_x + r.max_x) * 0.5f;
        const float cy = (r.min_y + r.max_y) * 0.5f;
        const float half = std::min(r.width(), r.height()) * 0.34f;
        ctx.draw_line(ktui::PointF{cx - half, cy}, ktui::PointF{cx + half, cy}, c, 1.5f);
        ctx.draw_line(ktui::PointF{cx, cy - half}, ktui::PointF{cx, cy + half}, c, 1.5f);
    };

    ktui::WidgetPtr nav = ktui::NavigationView()
        .menu_items({
            ktui::NavigationViewItem("processes",   "进程",         ktui::NavigationIcon::Collections),
            ktui::NavigationViewItem("performance", "性能",         ktui::NavigationIcon::Progress),
            ktui::NavigationViewItem("app_history", "应用历史记录", ktui::NavigationIcon::DateTime),
            ktui::NavigationViewItem("startup",     "启动应用",     ktui::NavigationIcon::Sparkles),
            ktui::NavigationViewItem("users",       "用户",         ktui::NavigationIcon::Home),
            ktui::NavigationViewItem("details",     "详细信息",     ktui::NavigationIcon::Controls),
            ktui::NavigationViewItem("services",    "服务",         ktui::NavigationIcon::System),
            ktui::NavigationViewItem("connections", "连接",         ktui::NavigationIcon::Motion)
        })
        .footer_items({
            ktui::NavigationViewItem("__run_new_task__", "运行新任务", ktui::NavigationIcon::None)
                .icon_painter(plus_icon_painter)
                .selects_on_invoked(false)
                .on_click([state]() {
                    ktm::ui::show_run_new_task_dialog(*state);
                })
        })
        .selected_id("processes")
        .pane_title("任务管理器")
        .pane_display_mode(ktui::NavigationPaneDisplayMode::Auto)
        .open_pane_length(196.0f)
        .is_back_button_visible(false)
        .is_settings_visible(true)
        .settings_label("设置")
        .page_builder([state](const std::string& id) -> ktui::WidgetPtr {
            if (id == "__settings__") return ktm::ui::build_settings_page(*state);
            if (id == "performance")  return ktm::ui::build_performance_page(*state);
            if (id == "app_history")  return ktm::ui::build_app_history_page(*state);
            if (id == "startup")      return ktm::ui::build_startup_page(*state);
            if (id == "users")        return ktm::ui::build_users_page(*state);
            if (id == "details")      return ktm::ui::build_details_page(*state);
            if (id == "services")     return ktm::ui::build_services_page(*state);
            if (id == "connections")  return ktm::ui::build_connections_page(*state);
            return ktm::ui::build_processes_page(*state);
        })
        .bind_two_way(state->nav_selected);

    win->set_content(std::move(nav));

    // Register global Task Manager shortcuts: F5 (refresh now), Alt+N (run new task), Ctrl+F (quick filter)
    win->focus_manager().register_shortcut(
        ktui::ShortcutActivator{ktui::LogicalKey::f5, false, false, false, false},
        [state]() -> bool {
            state->snapshot = state->engine.sample_once(state->engine.active_mask());
            state->last_sample_time = std::chrono::steady_clock::now();
            state->rev.set(state->rev.get() + 1);
            return true;
        });
    win->focus_manager().register_shortcut(
        ktui::ShortcutActivator{ktui::LogicalKey::key_n, false, false, true, false},
        [state]() -> bool {
            ktm::ui::show_run_new_task_dialog(*state);
            return true;
        });
    win->focus_manager().register_shortcut(
        ktui::ShortcutActivator{ktui::LogicalKey::key_f, true, false, false, false},
        [win = win.get()]() -> bool {
            if (auto sb = win->titlebar_center_box()) {
                win->focus_manager().request_focus(sb.get());
                win->request_redraw();
            }
            return true;
        });

    // Start background worker BEFORE win->show() so the 15ms fast_initial Tick 1
    // overlaps with window/swapchain creation and the process list is populated on frame 1!
    state->engine.set_active_mask(mask_for_page("processes"));
    state->engine.start(ktm::UpdateSpeed::Normal);
    win->show();

    std::thread smoke_thread;
    if (smoke_pages) {
        smoke_thread = std::thread([state, &app]() {
            const char* pages[] = {
                "performance", "app_history", "startup", "users",
                "details", "services", "connections", "__settings__", "performance", "processes"
            };
            const char* perf_devs[] = {"cpu", "mem", "disk:0", "net:0", "gpu:0", "battery"};
            for (const char* p : pages) {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                app.dispatcher().post_task([state, p]() {
                    state->nav_selected.set(p);
                });
                if (std::strcmp(p, "performance") == 0) {
                    for (const char* d : perf_devs) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(180));
                        app.dispatcher().post_task([state, d]() {
                            state->perf_selected.set(d);
                        });
                    }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            app.dispatcher().post_task([&app]() { app.quit(0); });
        });
    }

    // 24 FPS scroll-phase pacer active ONLY while viewing the Performance page (eliminates 144Hz GPU spin!)
    auto scroll_running = std::make_shared<std::atomic<bool>>(true);
    auto scroll_pending = std::make_shared<std::atomic<bool>>(false);
    std::thread scroll_thread([state, &app, on_perf_page, scroll_running, scroll_pending]() {
        while (scroll_running->load(std::memory_order_relaxed)) {
            if (!on_perf_page->load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(42)); // ~24 FPS
            if (!scroll_running->load(std::memory_order_relaxed) ||
                !on_perf_page->load(std::memory_order_relaxed)) {
                continue;
            }
            if (!scroll_pending->exchange(true, std::memory_order_acq_rel)) {
                app.dispatcher().post_task([state, scroll_pending]() {
                    scroll_pending->store(false, std::memory_order_release);
                    const int sp = state->update_speed_idx.get();
                    if (sp == 3) return; // Paused
                    const float interval = (sp == 0) ? 0.5f : ((sp == 2) ? 2.0f : 1.0f);
                    const auto now = std::chrono::steady_clock::now();
                    const float elapsed = std::chrono::duration<float>(now - state->last_sample_time).count();
                    const float phase = std::clamp(elapsed / interval, 0.0f, 0.999f);
                    state->chart_scroll_phase.set(phase);
                });
            }
        }
    });

    int rc = app.run();

    scroll_running->store(false, std::memory_order_relaxed);
    if (scroll_thread.joinable()) {
        scroll_thread.join();
    }
    if (smoke_thread.joinable()) {
        smoke_thread.join();
    }
    state->engine.unsubscribe(sub_token);
    state->engine.stop();
    if (SUCCEEDED(com_hr)) {
        ::CoUninitialize();
    }
    return rc;
}
