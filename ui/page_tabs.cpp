#include "ui_state.hpp"

#include <Windows.h>
#include <algorithm>
#include <cstdio>
#include <unordered_map>

namespace ktm::ui {

namespace {

std::string lower_copy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

} // namespace

// ==================== 1. App History ====================

ktui::WidgetPtr build_app_history_page(UiAppState& state) {
    auto visible_app_names = std::make_shared<std::vector<std::string>>();
    auto update_rows = [&state, visible_app_names](ktui::RenderDataGrid& grid) {
        if (!state.snapshot) return;
        const std::string q = lower_copy(state.search_query.get());
        std::vector<const ktm::AppHistoryEntry*> list;
        list.reserve(state.snapshot->app_history.size());
        for (const auto& e : state.snapshot->app_history) {
            if (!q.empty() && lower_copy(e.app_name).find(q) == std::string::npos &&
                lower_copy(e.package_family_name).find(q) == std::string::npos &&
                lower_copy(e.publisher).find(q) == std::string::npos) {
                continue;
            }
            list.push_back(&e);
        }

        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
        const int col = has_sort ? scol : 1; // Default: CPU time descending so active apps stay on top
        const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : true;

        std::stable_sort(list.begin(), list.end(), [&](const ktm::AppHistoryEntry* a, const ktm::AppHistoryEntry* b) {
            int ord = 0;
            switch (col) {
                case 0: {
                    auto la = lower_copy(a->app_name);
                    auto lb = lower_copy(b->app_name);
                    ord = (la < lb) ? -1 : ((la > lb) ? 1 : 0);
                    break;
                }
                case 1:
                    ord = (a->cpu_time_ms < b->cpu_time_ms) ? -1 : ((a->cpu_time_ms > b->cpu_time_ms) ? 1 : 0);
                    break;
                case 2:
                    ord = (a->network_bytes < b->network_bytes) ? -1 : ((a->network_bytes > b->network_bytes) ? 1 : 0);
                    break;
                case 3:
                    ord = (a->metered_network_bytes < b->metered_network_bytes)
                              ? -1
                              : ((a->metered_network_bytes > b->metered_network_bytes) ? 1 : 0);
                    break;
                case 4:
                    ord = (a->tile_updates_bytes < b->tile_updates_bytes)
                              ? -1
                              : ((a->tile_updates_bytes > b->tile_updates_bytes) ? 1 : 0);
                    break;
                default:
                    break;
            }
            if (ord == 0) return lower_copy(a->app_name) < lower_copy(b->app_name);
            return desc ? (ord > 0) : (ord < 0);
        });

        state.app_history_row_icons->clear();
        visible_app_names->clear();
        visible_app_names->reserve(list.size());
        std::vector<ktui::DataGridRow> rows;
        rows.reserve(list.size());
        for (const auto* e : list) {
            visible_app_names->push_back(e->app_name);
            std::string aid = "apph:" + e->package_family_name;
            (*state.app_history_row_icons)[aid] = resolve_row_icon(state.engine.icon_cache(), e->icon_path);
            ktui::DataGridRow r({
                e->app_name,
                fmt_cpu_time(e->cpu_time_ms * 10000ULL),
                fmt_bytes(e->network_bytes),
                fmt_bytes(e->metered_network_bytes),
                fmt_bytes(e->tile_updates_bytes)
            });
            r.id(std::move(aid));
            r.icon_svg("M0 0");
            rows.push_back(std::move(r));
        }
        grid.set_tree_rows(std::move(rows));
    };

    auto format_since = [](const UiAppState& st) -> std::string {
        const std::string dt = (st.snapshot && !st.snapshot->app_history_since_date.empty())
            ? st.snapshot->app_history_since_date
            : KTMT("Today");
        return KTMT("Since ") + dt + KTMT(" — resource usage for the current user and system accounts.");
    };

    auto reset_usage_history = [&state]() {
        state.engine.reset_app_history();
        state.app_history_reset_time_ft = state.engine.app_history_reset_time_ft();
        save_ui_config(state);
    };

    return ktui::VStack {
        ktui::Box {
            ktui::VStack {
                ktui::HStack {
                    ktui::Text(format_since(state))
                        .font_size(12.0f)
                        .color(ktui::ThemeContext::current().colors.text_secondary)
                        .bind(state.rev, [&state, format_since](ktui::RenderText& t, uint64_t) {
                            t.set_text(format_since(state));
                        }),
                    ktui::Visibility {
                        ktui::HyperlinkButton(KTMT("Elevate to load system history (SRUDB)"))
                            .on_click([&state]() { relaunch_self_as_admin(state); })
                    }
                    .visible(false)
                    .bind(state.rev, [&state](ktui::RenderVisibility& v, uint64_t) {
                        v.set_visible(state.snapshot && !state.snapshot->srum_loaded && !state.snapshot->is_elevated);
                    }),
                    ktui::Visibility {
                        ktui::Text("")
                            .font_size(12.0f)
                            .color(ktui::ThemeContext::current().colors.text_secondary)
                            .bind(state.rev, [&state](ktui::RenderText& t, uint64_t) {
                                if (state.snapshot && !state.snapshot->srum_status.empty()) {
                                    t.set_text(state.snapshot->srum_status);
                                }
                            })
                    }
                    .visible(false)
                    .bind(state.rev, [&state](ktui::RenderVisibility& v, uint64_t) {
                        v.set_visible(state.snapshot && !state.snapshot->srum_loaded &&
                                      state.snapshot->is_elevated && !state.snapshot->srum_status.empty());
                    }),
                    ktui::Spacer(),
                    ktui::HyperlinkButton(KTMT("Delete usage history"))
                        .on_click(reset_usage_history)
                }
                .align_items(ktui::AlignItems::Center)
                .spacing(12.0f)
            }
            .spacing(2.0f)
            .align_items(ktui::AlignItems::Stretch)
        }
        .padding(8.0f, 14.0f),
        ktui::Expanded {
            ktui::DataGrid()
                .columns({
                    ktui::DataGridColumn(KTMT("Name")).width(300.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("CPU time")).width(120.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Network")).width(120.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Metered network")).width(140.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Tile updates")).width(120.0f).sortable(true).numeric(true)
                })
                .row_height(30.0f)
                .tabular_nums(true)
                .style(RealIconDataGridStyle(state.app_history_row_icons))
                .context_menu_builder([reset_usage_history, visible_app_names](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                    std::string app_name;
                    if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < visible_app_names->size()) {
                        app_name = (*visible_app_names)[static_cast<size_t>(ev.vis_row)];
                    }
                    std::vector<ktui::MenuFlyoutItem> items;
                    if (!app_name.empty()) {
                        items.push_back(ktui::MenuFlyoutItem(KTMT("Search online")).on_click([app_name]() {
                            ktm::SystemController::search_online(app_name);
                        }));
                        items.push_back(ktui::MenuFlyoutItem::separator());
                    }
                    items.push_back(ktui::MenuFlyoutItem(KTMT("Delete usage history")).on_click(reset_usage_history));
                    return items;
                })
                .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
                .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); })
        }
    }
    .align_items(ktui::AlignItems::Stretch)
    .spacing(0.0f);
}

// ==================== 2. Startup Apps ====================

ktui::WidgetPtr build_startup_page(UiAppState& state) {
    auto update_rows = [&state](ktui::RenderDataGrid& grid) {
        if (!state.snapshot) return;
        auto list = ktm::SnapshotQuery::query_startup_apps(*state.snapshot, state.search_query.get());

        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
        const int col = has_sort ? scol : 0;
        const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

        std::stable_sort(list.begin(), list.end(), [&](const ktm::StartupAppInfo* a, const ktm::StartupAppInfo* b) {
            int ord = 0;
            if (col == 0) {
                auto la = lower_copy(a->name), lb = lower_copy(b->name);
                ord = (la < lb) ? -1 : ((la > lb) ? 1 : 0);
            } else if (col == 1) {
                auto la = lower_copy(a->publisher), lb = lower_copy(b->publisher);
                ord = (la < lb) ? -1 : ((la > lb) ? 1 : 0);
            } else if (col == 2) {
                ord = (a->enabled < b->enabled) ? -1 : ((a->enabled > b->enabled) ? 1 : 0);
            } else if (col == 3) {
                auto la = lower_copy(a->target_path), lb = lower_copy(b->target_path);
                ord = (la < lb) ? -1 : ((la > lb) ? 1 : 0);
            }
            if (ord == 0) return lower_copy(a->name) < lower_copy(b->name);
            return desc ? (ord > 0) : (ord < 0);
        });

        state.startup_row_icons->clear();
        state.startup_sorted_items.clear();
        state.startup_sorted_items.reserve(list.size());
        std::vector<ktui::DataGridRow> rows;
        rows.reserve(list.size());
        for (const auto* item : list) {
            state.startup_sorted_items.push_back(*item);
            std::string sid = "st:" + item->id;
            (*state.startup_row_icons)[sid] = resolve_row_icon(state.engine.icon_cache(), item->target_path);
            ktui::DataGridRow r({
                item->name,
                item->publisher.empty() ? "-" : item->publisher,
                item->enabled ? KTMT("Enabled") : KTMT("Disabled"),
                item->target_path.empty() ? item->id : item->target_path
            });
            r.id(std::move(sid));
            r.icon_svg("M0 0");
            rows.push_back(std::move(r));
        }
        grid.set_tree_rows(std::move(rows));
    };

    auto toggle_selected = [&state](bool enable) {
        int idx = state.selected_startup_idx.get();
        if (idx < 0 || static_cast<size_t>(idx) >= state.startup_sorted_items.size()) {
            ktui::Toast(KTMT("Select a startup app first")).title(KTMT("Startup apps")).severity(ktui::ToastSeverity::Warning).show();
            return;
        }
        auto st = ktm::StartupController::set_startup_enabled(state.startup_sorted_items[static_cast<size_t>(idx)], enable);
        notify_status(enable ? KTMT("Enable startup item") : KTMT("Disable startup item"), st);
    };

    auto format_bios = [](const UiAppState& st) -> std::string {
        if (!st.snapshot || st.snapshot->last_bios_time_ms == 0) {
            return KTMT("Last BIOS time: -");
        }
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), KTMT("Last BIOS time: %.1f s"),
                      static_cast<double>(st.snapshot->last_bios_time_ms) / 1000.0);
        return buf;
    };

    return ktui::VStack {
        ktui::Box {
            ktui::HStack {
                ktui::Spacer(),
                ktui::Text(format_bios(state))
                    .font_size(12.0f)
                    .tabular_nums(true)
                    .color(ktui::ThemeContext::current().colors.text_secondary)
                    .bind(state.rev, [&state, format_bios](ktui::RenderText& t, uint64_t) {
                        t.set_text(format_bios(state));
                    })
            }
            .align_items(ktui::AlignItems::Center)
        }
        .padding(8.0f, 14.0f),
        ktui::Expanded {
            ktui::DataGrid()
                .columns({
                    ktui::DataGridColumn(KTMT("Name")).width(240.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Publisher")).width(180.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Status")).width(90.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("Location / identifier")).width(340.0f).sortable(true)
                })
                .row_height(30.0f)
                .style(RealIconDataGridStyle(state.startup_row_icons))
                .on_row_selected([&state](size_t idx) {
                    state.selected_startup_idx.set(static_cast<int>(idx));
                })
                .context_menu_builder([&state, toggle_selected](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                    if (ev.vis_row >= 0) state.selected_startup_idx.set(ev.vis_row);
                    int idx = state.selected_startup_idx.get();
                    if (idx < 0 || static_cast<size_t>(idx) >= state.startup_sorted_items.size()) return {};
                    const auto item = state.startup_sorted_items[static_cast<size_t>(idx)];
                    std::string target = item.target_path;
                    std::string name = item.name;
                    return {
                        ktui::MenuFlyoutItem(KTMT("Enable")).disabled(item.enabled).on_click([toggle_selected]() { toggle_selected(true); }),
                        ktui::MenuFlyoutItem(KTMT("Disable")).disabled(!item.enabled).on_click([toggle_selected]() { toggle_selected(false); }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Delete startup item")).on_click([item]() {
                            ktui::ContentDialog(KTMT("Delete startup item"))
                                .content(KTMT("Permanently delete startup item “") + item.name + KTMT("”? This cannot be undone."))
                                .primary_button(KTMT("Delete"))
                                .close_button(KTMT("Cancel"))
                                .on_result([item](ktui::ContentDialogResult res) {
                                    if (res == ktui::ContentDialogResult::Primary) {
                                        notify_status(KTMT("Delete startup item"), ktm::StartupController::delete_startup_entry(item));
                                    }
                                })
                                .show();
                        }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Open file location")).disabled(target.empty()).on_click([target]() {
                            notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(target));
                        }),
                        ktui::MenuFlyoutItem(KTMT("Search online")).on_click([name]() {
                            ktm::SystemController::search_online(name);
                        }),
                        ktui::MenuFlyoutItem(KTMT("Properties")).disabled(target.empty()).on_click([target]() {
                            notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(target));
                        })
                    };
                })
                .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
                .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); })
        }
    }
    .align_items(ktui::AlignItems::Stretch)
    .spacing(0.0f);
}

// ==================== 3. Users (1:1 Expandable Tree) ====================

ktui::WidgetPtr build_users_page(UiAppState& state) {
    auto update_rows = [&state](ktui::RenderDataGrid& grid) {
        if (!state.snapshot) return;
        const auto& snap = *state.snapshot;
        const auto& perf = snap.performance;

        double max_disk = 0.0;
        for (const auto& d : perf.disks) {
            if (d.active_time_percent > max_disk) max_disk = d.active_time_percent;
        }
        double total_net_bps = 0.0;
        uint64_t total_link_bps = 0;
        for (const auto& n : perf.networks) {
            if (n.connected) {
                total_net_bps += (n.send_bps + n.recv_bps);
                total_link_bps += n.link_speed_bps;
            }
        }
        double net_pct = (total_link_bps > 0) ? std::min(100.0, total_net_bps * 100.0 / static_cast<double>(total_link_bps)) : 0.0;

        grid.update_column_summary(2, fmt_percent(perf.cpu.total_utilization, 0));
        grid.update_column_summary(3, fmt_percent(perf.memory.utilization_percent, 0));
        grid.update_column_summary(4, fmt_percent(max_disk, 0));
        grid.update_column_summary(5, fmt_percent(net_pct, 0));

        std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
        pid_map.reserve(snap.processes.size());
        for (const auto& p : snap.processes) {
            pid_map.emplace(p.pid, &p);
        }

        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
        const int col = has_sort ? scol : 0;
        const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

        state.user_row_sessions.clear();
        state.user_row_pids.clear();
        state.user_row_icons->clear();

        std::vector<ktui::DataGridRow> roots;
        roots.reserve(snap.users.size());

        for (const auto& u : snap.users) {
            const bool expanded = (state.collapsed_users.count(u.session_id) == 0);
            std::string u_title = u.user_name + " (" + std::to_string(u.process_pids.size()) + ")";
            double u_mem_pct = (perf.memory.total_physical_bytes > 0)
                                   ? (static_cast<double>(u.memory_bytes) * 100.0 /
                                      static_cast<double>(perf.memory.total_physical_bytes))
                                   : 0.0;

            ktui::DataGridRow urow({
                u_title,
                user_state_label(u.state),
                fmt_percent(u.cpu_percent),
                fmt_bytes(u.memory_bytes),
                fmt_rate_mb(u.disk_bytes_per_sec),
                fmt_net_mbps(u.network_bytes_per_sec * 8.0)
            });
            urow.id("usr:" + std::to_string(u.session_id));
            urow.is_expanded(expanded);
            urow.cell_meta({
                ktui::DataGridCellMeta{},
                ktui::DataGridCellMeta{},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.cpu_percent)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u_mem_pct * 2.0)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.disk_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)}
            });

            state.user_row_sessions.push_back(u.session_id);
            state.user_row_pids.push_back(0);

            std::vector<const ktm::ProcessInfo*> u_procs;
            u_procs.reserve(u.process_pids.size());
            for (uint32_t pid : u.process_pids) {
                auto it = pid_map.find(pid);
                if (it != pid_map.end()) u_procs.push_back(it->second);
            }

            std::stable_sort(u_procs.begin(), u_procs.end(), [&](const ktm::ProcessInfo* a, const ktm::ProcessInfo* b) {
                int ord = 0;
                if (col == 0) {
                    auto la = lower_copy(a->display_name), lb = lower_copy(b->display_name);
                    ord = (la < lb) ? -1 : ((la > lb) ? 1 : 0);
                } else if (col == 2) {
                    ord = (a->cpu_percent < b->cpu_percent) ? -1 : ((a->cpu_percent > b->cpu_percent) ? 1 : 0);
                } else if (col == 3) {
                    ord = (a->private_working_set_bytes < b->private_working_set_bytes)
                              ? -1
                              : ((a->private_working_set_bytes > b->private_working_set_bytes) ? 1 : 0);
                } else if (col == 4) {
                    ord = (a->disk_total_bytes_per_sec < b->disk_total_bytes_per_sec)
                              ? -1
                              : ((a->disk_total_bytes_per_sec > b->disk_total_bytes_per_sec) ? 1 : 0);
                } else if (col == 5) {
                    ord = (a->network_bytes_per_sec < b->network_bytes_per_sec)
                              ? -1
                              : ((a->network_bytes_per_sec > b->network_bytes_per_sec) ? 1 : 0);
                }
                if (ord == 0) return a->pid < b->pid;
                return desc ? (ord > 0) : (ord < 0);
            });

            std::vector<ktui::DataGridRow> children;
            children.reserve(u_procs.size());
            for (const auto* p : u_procs) {
                std::string st_str = p->is_efficiency_mode
                                         ? KTMT("Efficiency mode")
                                         : (p->status == ktm::ProcessStatus::Running ? "" : proc_status_label(p->status));
                double pm_pct = (perf.memory.total_physical_bytes > 0)
                                    ? (static_cast<double>(p->private_working_set_bytes) * 100.0 /
                                       static_cast<double>(perf.memory.total_physical_bytes))
                                    : 0.0;
                ktui::DataGridRow crow({
                    p->display_name,
                    st_str,
                    fmt_percent(p->cpu_percent),
                    fmt_bytes(p->private_working_set_bytes),
                    fmt_rate_mb(p->disk_total_bytes_per_sec),
                    fmt_net_mbps(p->network_bytes_per_sec * 8.0)
                });
                std::string uid = "up:" + std::to_string(p->pid);
                crow.id(uid);
                crow.icon_svg("M0 0");
                (*state.user_row_icons)[uid] = resolve_row_icon(state.engine.icon_cache(), p->image_path);
                crow.cell_meta({
                    ktui::DataGridCellMeta{},
                    efficiency_status_cell_meta(p->is_efficiency_mode),
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->cpu_percent)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(pm_pct * 2.5)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->disk_total_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)}
                });
                children.push_back(std::move(crow));
                if (expanded) {
                    state.user_row_sessions.push_back(u.session_id);
                    state.user_row_pids.push_back(p->pid);
                }
            }
            urow.children(std::move(children));
            roots.push_back(std::move(urow));
        }

        grid.set_tree_rows(std::move(roots));
    };

    return ktui::DataGrid()
            .columns({
                ktui::DataGridColumn(KTMT("Users")).width(260.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(106.0f).sortable(true),
                ktui::DataGridColumn("CPU").summary("0%").width(90.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Memory")).summary("0%").width(115.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Disk")).summary("0%").width(105.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Network")).summary("0%").width(105.0f).sortable(true).numeric(true)
            })
            .row_height(30.0f)
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.user_row_icons))
            .on_row_selected([&state](size_t idx) { state.selected_user_idx.set(static_cast<int>(idx)); })
            .on_row_expanded([&state](const std::string& row_id, bool expanded) {
                if (row_id.rfind("usr:", 0) == 0) {
                    uint32_t sid = static_cast<uint32_t>(std::strtoul(row_id.c_str() + 4, nullptr, 10));
                    if (expanded) state.collapsed_users.erase(sid);
                    else state.collapsed_users.insert(sid);
                }
            })
            .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                int idx = state.selected_user_idx.get();
                if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.user_row_pids.size()) {
                    idx = ev.vis_row;
                    state.selected_user_idx.set(idx);
                }
                if (idx < 0 || static_cast<size_t>(idx) >= state.user_row_pids.size()) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Manage user accounts")).on_click([]() {
                            auto st = ktm::SystemController::run_new_task("control.exe", "userpasswords", false);
                            notify_status(KTMT("Manage user accounts"), st);
                        })
                    };
                }
                uint32_t pid = state.user_row_pids[static_cast<size_t>(idx)];
                uint32_t sid = state.user_row_sessions[static_cast<size_t>(idx)];
                if (pid == 0) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Disconnect")).on_click([sid]() {
                            notify_status(KTMT("Disconnect user session"), ktm::UserController::disconnect_session(sid));
                        }),
                        ktui::MenuFlyoutItem(KTMT("Sign out")).on_click([sid]() {
                            notify_status(KTMT("Sign out user session"), ktm::UserController::logoff_session(sid));
                        }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Manage user accounts")).on_click([]() {
                            auto st = ktm::SystemController::run_new_task("control.exe", "userpasswords", false);
                            notify_status(KTMT("Manage user accounts"), st);
                        })
                    };
                }
                const auto* proc = state.snapshot ? ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid) : nullptr;
                std::string ppath = proc ? proc->image_path : "";
                bool is_eff = proc ? proc->is_efficiency_mode : false;
                return {
                    ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)")).on_click([&state, pid]() {
                        show_process_inspector_dialog(state, pid);
                    }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("End task")).on_click([pid]() {
                        notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
                    }),
                    ktui::MenuFlyoutItem(KTMT("Efficiency mode"))
                        .is_checkable(true)
                        .checked(is_eff)
                        .on_click([pid, is_eff]() {
                            notify_status(KTMT("Efficiency mode"), ktm::ProcessController::set_efficiency_mode(pid, !is_eff));
                        }),
                    ktui::MenuFlyoutItem(KTMT("Go to details")).on_click([&state, pid]() {
                        state.selected_detail_pid.set(pid);
                        state.pending_select_detail_pid = pid;
                        state.nav_selected.set("details");
                    }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Open file location"))
                        .disabled(ppath.empty())
                        .on_click([ppath]() {
                            notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(ppath));
                        }),
                    ktui::MenuFlyoutItem(KTMT("Properties"))
                        .disabled(ppath.empty())
                        .on_click([ppath]() {
                            notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(ppath));
                        })
                };
            })
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); });
}

// ==================== 4. Services ====================

ktui::WidgetPtr build_services_page(UiAppState& state) {
    auto update_rows = [&state](ktui::RenderDataGrid& grid) {
        if (!state.snapshot) return;
        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
        ktm::ServiceSortColumn col_enum = ktm::ServiceSortColumn::Name;
        if (has_sort) {
            if (scol == 1) col_enum = ktm::ServiceSortColumn::Pid;
            else if (scol == 2) col_enum = ktm::ServiceSortColumn::Description;
            else if (scol == 3) col_enum = ktm::ServiceSortColumn::Status;
            else if (scol == 4) col_enum = ktm::ServiceSortColumn::Group;
        }
        const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

        auto list = ktm::SnapshotQuery::query_services(
            *state.snapshot, col_enum, {state.search_query.get(), desc});

        state.service_row_names.clear();
        state.service_row_pids.clear();
        state.service_row_icons->clear();
        state.service_row_names.reserve(list.size());
        state.service_row_pids.reserve(list.size());

        static const std::string kSystemServiceIconPath = []() -> std::string {
            wchar_t sys_dir[MAX_PATH]{};
            const UINT len = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                std::wstring full(sys_dir, len);
                if (!full.empty() && full.back() != L'\\') full += L'\\';
                full += L"filemgmt.dll";
                int need = ::WideCharToMultiByte(CP_UTF8, 0, full.c_str(), -1, nullptr, 0, nullptr, nullptr);
                if (need > 1) {
                    std::string out(static_cast<size_t>(need - 1), '\0');
                    ::WideCharToMultiByte(CP_UTF8, 0, full.c_str(), -1, out.data(), need, nullptr, nullptr);
                    return out;
                }
            }
            return "C:\\Windows\\System32\\filemgmt.dll";
        }();
        const CachedRowIcon svc_icon = resolve_row_icon(state.engine.icon_cache(), kSystemServiceIconPath);

        std::vector<ktui::DataGridRow> rows;
        rows.reserve(list.size());
        for (const auto* s : list) {
            state.service_row_names.push_back(s->name);
            state.service_row_pids.push_back(s->pid);
            std::string sid = "svc:" + s->name;
            (*state.service_row_icons)[sid] = svc_icon;
            ktui::DataGridRow r({
                s->name,
                s->pid > 0 ? std::to_string(s->pid) : "",
                s->description,
                service_state_label(s->state),
                s->group
            });
            r.id(std::move(sid));
            r.icon_svg("M0 0");
            rows.push_back(std::move(r));
        }
        grid.set_tree_rows(std::move(rows));

        if (state.pending_select_service_pid != 0) {
            const uint32_t target = state.pending_select_service_pid;
            state.pending_select_service_pid = 0;
            for (size_t i = 0; i < state.service_row_pids.size(); ++i) {
                if (state.service_row_pids[i] == target) {
                    if (grid.select_row_by_id("svc:" + state.service_row_names[i], true)) {
                        state.selected_service_idx.set(static_cast<int>(i));
                    }
                    break;
                }
            }
        }
    };

    auto svc_action = [&state](int kind) {
        int idx = state.selected_service_idx.get();
        if (idx < 0 || static_cast<size_t>(idx) >= state.service_row_names.size()) {
            ktui::Toast(KTMT("Select a service first")).title(KTMT("Services")).severity(ktui::ToastSeverity::Warning).show();
            return;
        }
        const std::string& name = state.service_row_names[static_cast<size_t>(idx)];
        if (kind == 0) notify_status(KTMT("Start service ") + name, ktm::ServiceController::start_service(name));
        else if (kind == 1) notify_status(KTMT("Stop service ") + name, ktm::ServiceController::stop_service(name));
        else if (kind == 2) notify_status(KTMT("Restart service ") + name, ktm::ServiceController::restart_service(name));
    };

    return ktui::DataGrid()
            .columns({
                ktui::DataGridColumn(KTMT("Name")).width(180.0f).sortable(true),
                ktui::DataGridColumn("PID").width(76.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Description")).width(320.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(96.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Group")).width(160.0f).sortable(true)
            })
            .row_height(28.0f)
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.service_row_icons))
            .on_row_selected([&state](size_t idx) { state.selected_service_idx.set(static_cast<int>(idx)); })
            .context_menu_builder([&state, svc_action](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                if (ev.vis_row >= 0) state.selected_service_idx.set(ev.vis_row);
                int idx = state.selected_service_idx.get();
                if (idx < 0 || static_cast<size_t>(idx) >= state.service_row_names.size()) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Open services")).on_click([]() {
                            ktm::SystemController::open_services_mmc();
                        })
                    };
                }
                std::string sname = state.service_row_names[static_cast<size_t>(idx)];
                uint32_t spid = state.service_row_pids[static_cast<size_t>(idx)];
                return {
                    ktui::MenuFlyoutItem(KTMT("Start")).on_click([svc_action]() { svc_action(0); }),
                    ktui::MenuFlyoutItem(KTMT("Stop")).on_click([svc_action]() { svc_action(1); }),
                    ktui::MenuFlyoutItem(KTMT("Restart")).on_click([svc_action]() { svc_action(2); }),
                    ktui::MenuFlyoutItem(KTMT("Startup type")).sub_items({
                        ktui::MenuFlyoutItem(KTMT("Automatic")).on_click([sname]() {
                            notify_status(KTMT("Set startup type"), ktm::ServiceController::set_startup_type(sname, ktm::ServiceStartupType::Automatic));
                        }),
                        ktui::MenuFlyoutItem(KTMT("Automatic (delayed)")).on_click([sname]() {
                            notify_status(KTMT("Set startup type"), ktm::ServiceController::set_startup_type(sname, ktm::ServiceStartupType::AutomaticDelayed));
                        }),
                        ktui::MenuFlyoutItem(KTMT("Manual")).on_click([sname]() {
                            notify_status(KTMT("Set startup type"), ktm::ServiceController::set_startup_type(sname, ktm::ServiceStartupType::Manual));
                        }),
                        ktui::MenuFlyoutItem(KTMT("Disable")).on_click([sname]() {
                            notify_status(KTMT("Set startup type"), ktm::ServiceController::set_startup_type(sname, ktm::ServiceStartupType::Disabled));
                        })
                    }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Open services")).on_click([]() {
                        ktm::SystemController::open_services_mmc();
                    }),
                    ktui::MenuFlyoutItem(KTMT("Search online")).on_click([sname]() {
                        ktm::SystemController::search_online(sname);
                    }),
                    ktui::MenuFlyoutItem(KTMT("Go to details"))
                        .disabled(spid == 0)
                        .on_click([&state, spid]() {
                            state.selected_detail_pid.set(spid);
                            state.pending_select_detail_pid = spid;
                            state.nav_selected.set("details");
                        })
                };
            })
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
            .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); });
}

// ==================== 5. Settings ("__settings__") ====================

ktui::WidgetPtr build_settings_page(UiAppState& state) {
    const bool elevated = ktm::SystemController::is_elevated();

    ensure_system_fonts(state);

    std::vector<ktui::ComboBoxItem> font_family_items;
    font_family_items.reserve(state.system_fonts.size() + 1);
    font_family_items.emplace_back(KTMT(kSystemDefaultFontLabel));
    for (const auto& family : state.system_fonts) {
        font_family_items.emplace_back(family);
    }

    std::vector<ktui::ComboBoxItem> font_weight_items;
    font_weight_items.reserve(kFontWeightOptionCount);
    for (int i = 0; i < kFontWeightOptionCount; ++i) {
        font_weight_items.emplace_back(KTMT(kFontWeightOptions[i].label));
    }

    std::vector<ktui::ComboBoxItem> language_items;
    language_items.reserve(ktm::i18n::kLanguageCount);
    for (int i = 0; i < ktm::i18n::kLanguageCount; ++i) {
        language_items.emplace_back(ktm::i18n::language_name(static_cast<ktm::i18n::Language>(i)));
    }

    return ktui::ScrollView {
        ktui::Box {
            ktui::VStack {
                ktui::SettingsCard(KTMT("Language"))
                    .description(KTMT("Interface display language; follows the system by default"))
                    .child(
                        ktui::ComboBox(std::move(language_items))
                            .selected_index(state.language_idx.get())
                            .width(200.0f)
                            .on_change([&state](int idx, const std::string&) {
                                const int clamped = std::clamp(idx, 0, ktm::i18n::kLanguageCount - 1);
                                state.language_idx.set(clamped);
                                ktm::i18n::set_language(static_cast<ktm::i18n::Language>(clamped));
                                save_ui_config(state);
                                // 延后到事件处理返回后再重建，避免在控件回调中销毁自身
                                if (state.app) {
                                    state.app->dispatcher().post_task([&state]() {
                                        if (state.rebuild_ui) state.rebuild_ui();
                                    });
                                } else if (state.rebuild_ui) {
                                    state.rebuild_ui();
                                }
                            })
                            .bind_two_way(state.language_idx)
                    ),

                ktui::SettingsCard(KTMT("App theme"))
                    .description(KTMT("Switch between light and dark Fluent 2 themes"))
                    .child(
                        ktui::ToggleSwitch(KTMT("Dark mode"))
                            .checked(state.is_dark.get())
                            .on_change([&state](bool dark) {
                                if (state.app) {
                                    state.app->set_theme(dark ? ktui::Theme::dark() : ktui::Theme::light());
                                }
                                save_ui_config(state);
                            })
                            .bind_two_way(state.is_dark)
                    ),

                ktui::SettingsCard(KTMT("Interface font"))
                    .description(KTMT("Choose an installed system font; text without an explicit font uses it"))
                    .child(
                        ktui::ComboBox(std::move(font_family_items))
                            .selected_index(state.font_family_idx.get())
                            .width(260.0f)
                            .on_change([&state](int idx, const std::string&) {
                                const int clamped = std::clamp(idx, 0, static_cast<int>(state.system_fonts.size()));
                                state.font_family_idx.set(clamped);
                                apply_font_family(state, clamped);
                                save_ui_config(state);
                            })
                    ),

                ktui::SettingsCard(KTMT("Font size"))
                    .description(KTMT("Base body font size (9–28); headings and captions scale proportionally"))
                    .child(
                        ktui::NumberBox(state.font_size.get())
                            .minimum(static_cast<double>(kMinFontSize))
                            .maximum(static_cast<double>(kMaxFontSize))
                            .small_change(1.0)
                            .precision(0)
                            .width(165.0f)
                            .on_change([&state](double value) {
                                const double clamped = std::clamp(value, static_cast<double>(kMinFontSize), static_cast<double>(kMaxFontSize));
                                state.font_size.set(clamped);
                                apply_font_size(state, clamped);
                                save_ui_config(state);
                            })
                    ),

                ktui::SettingsCard(KTMT("Font weight"))
                    .description(KTMT("Set the regular body weight; headings and emphasis keep their hierarchy"))
                    .child(
                        ktui::ComboBox(std::move(font_weight_items))
                            .selected_index(state.font_weight_idx.get())
                            .width(200.0f)
                            .on_change([&state](int idx, const std::string&) {
                                const int clamped = std::clamp(idx, 0, kFontWeightOptionCount - 1);
                                state.font_weight_idx.set(clamped);
                                apply_font_weight(state, clamped);
                                save_ui_config(state);
                            })
                    ),

                ktui::SettingsCard(KTMT("Window backdrop"))
                    .description(KTMT("Adjust Windows 11 native Mica and solid background effects"))
                    .child(
                        ktui::ComboBox {
                            ktui::ComboBoxItem(KTMT("Mica")),
                            ktui::ComboBoxItem(KTMT("Mica Alt")),
                            ktui::ComboBoxItem(KTMT("Solid color"))
                        }
                        .selected_index(state.backdrop_idx.get())
                        .width(165.0f)
                        .on_change([&state](int idx, const std::string&) {
                            static constexpr ktui::WindowBackdrop kMap[] = {
                                ktui::WindowBackdrop::Mica,
                                ktui::WindowBackdrop::MicaAlt,
                                ktui::WindowBackdrop::None
                            };
                            if (state.window && idx >= 0 && idx < 3) {
                                state.window->set_backdrop(kMap[idx]);
                            }
                            save_ui_config(state);
                        })
                        .bind_two_way(state.backdrop_idx)
                    ),

                ktui::SettingsCard(KTMT("Default start page"))
                    .description(KTMT("Page opened by default when Task Manager starts"))
                    .child(
                        ktui::ComboBox {
                            ktui::ComboBoxItem(KTMT("Processes")),
                            ktui::ComboBoxItem(KTMT("Performance")),
                            ktui::ComboBoxItem(KTMT("App history")),
                            ktui::ComboBoxItem(KTMT("Startup apps")),
                            ktui::ComboBoxItem(KTMT("Users")),
                            ktui::ComboBoxItem(KTMT("Details")),
                            ktui::ComboBoxItem(KTMT("Services")),
                            ktui::ComboBoxItem(KTMT("Connections"))
                        }
                        .selected_index(state.default_page_idx.get())
                        .width(165.0f)
                        .on_change([&state](int, const std::string&) {
                            save_ui_config(state);
                        })
                        .bind_two_way(state.default_page_idx)
                    ),

                ktui::SettingsCard(KTMT("Real-time update speed"))
                    .description(KTMT("Control the kernel sampling rate (press Space to pause/resume quickly)"))
                    .child(
                        ktui::ComboBox {
                            ktui::ComboBoxItem(KTMT("High (0.5 s)")),
                            ktui::ComboBoxItem(KTMT("Normal (1.0 s)")),
                            ktui::ComboBoxItem(KTMT("Low (2.0 s)")),
                            ktui::ComboBoxItem(KTMT("Paused"))
                        }
                        .selected_index(state.update_speed_idx.get())
                        .width(165.0f)
                        .on_change([&state](int idx, const std::string&) {
                            apply_update_speed(state, idx);
                            save_ui_config(state);
                        })
                        .bind_two_way(state.update_speed_idx)
                    ),

                ktui::SettingsCard(KTMT("Byte unit system"))
                    .description(KTMT("Switch the unit standard for memory, disk, network, and other capacity values"))
                    .child(
                        ktui::ComboBox {
                            ktui::ComboBoxItem(KTMT("Traditional (KB / MB / GB)")),
                            ktui::ComboBoxItem(KTMT("Binary IEC (KiB / MiB / GiB)")),
                            ktui::ComboBoxItem(KTMT("Decimal SI (kB / MB / GB)"))
                        }
                        .selected_index(state.byte_unit_idx.get())
                        .width(210.0f)
                        .on_change([&state](int idx, const std::string&) {
                            set_byte_unit_mode(idx);
                            state.rev.set(state.rev.get() + 1);
                            save_ui_config(state);
                        })
                        .bind_two_way(state.byte_unit_idx)
                    ),

                ktui::SettingsCard(KTMT("File lock inspector"))
                    .description(KTMT("Quickly find processes locking a file using Windows Restart Manager"))
                    .child(
                        ktui::Button(KTMT("Choose file to check..."))
                            .variant(ktui::ButtonVariant::Standard)
                            .on_click([&state]() {
                                show_file_lock_inspector_flow(state);
                            })
                    ),

                ktui::SettingsCard(KTMT("Refresh data now"))
                    .description(KTMT("Manually trigger a full kernel sample (works even while updates are paused)"))
                    .child(
                        ktui::Button(KTMT("Refresh now (F5)"))
                            .variant(ktui::ButtonVariant::Standard)
                            .on_click([&state]() {
                                state.snapshot = state.engine.sample_once(state.engine.active_mask());
                                state.rev.set(state.rev.get() + 1);
                            })
                    ),

                ktui::SettingsCard(KTMT("Always on top"))
                    .description(KTMT("Keep the Task Manager window above other windows"))
                    .child(
                        ktui::ToggleSwitch()
                            .checked(state.always_on_top.get())
                            .on_change([&state](bool on) {
                                if (state.window) {
                                    state.window->set_always_on_top(on);
                                    state.window->request_redraw();
                                }
                                save_ui_config(state);
                            })
                            .bind_two_way(state.always_on_top)
                    ),

                ktui::SettingsCard(KTMT("Minimize to tray on close"))
                    .description(KTMT("Hide to the notification area when closing; exit fully from the tray menu"))
                    .child(
                        ktui::ToggleSwitch()
                            .checked(state.minimize_to_tray.get())
                            .on_change([&state](bool) {
                                save_ui_config(state);
                            })
                            .bind_two_way(state.minimize_to_tray)
                    ),

                ktui::SettingsCard(KTMT("Auto-elevate on startup"))
                    .description(KTMT("If started as a standard user, automatically try to start as administrator"))
                    .child(
                        ktui::ToggleSwitch()
                            .checked(state.auto_elevate_on_startup.get())
                            .on_change([&state](bool) {
                                save_ui_config(state);
                            })
                            .bind_two_way(state.auto_elevate_on_startup)
                    ),

                ktui::SettingsCard(KTMT("Replace system Task Manager"))
                    .description(KTMT("When enabled, Ctrl+Shift+Esc, taskbar right-click, and other system entry points open this Task Manager (requires administrator rights)"))
                    .child(
                        ktui::ToggleSwitch()
                            .checked(state.replace_system_taskmgr.get())
                            .on_change([&state](bool enable) {
                                auto st = ktm::SystemController::set_replace_system_task_manager(enable);
                                if (!st.ok()) {
                                    notify_status(KTMT("Replace system Task Manager"), st);
                                    const bool actual = ktm::SystemController::is_replacing_system_task_manager();
                                    if (state.app) {
                                        state.app->dispatcher().post_task([&state, actual]() {
                                            state.replace_system_taskmgr.set(actual);
                                        });
                                    } else {
                                        state.replace_system_taskmgr.set(actual);
                                    }
                                }
                            })
                            .bind_two_way(state.replace_system_taskmgr)
                    ),

                ktui::SettingsCard(KTMT("Open native Task Manager"))
                    .description(KTMT("Launch the built-in Windows Task Manager directly (works even when replacement is enabled)"))
                    .child(
                        ktui::Button(KTMT("Open native Task Manager"))
                            .variant(ktui::ButtonVariant::Standard)
                            .on_click([]() {
                                auto st = ktm::SystemController::open_native_task_manager();
                                if (!st.ok()) {
                                    notify_status(KTMT("Open native Task Manager"), st);
                                }
                            })
                    ),

                ktui::SettingsCard(KTMT("Privilege status"))
                    .description(elevated ? KTMT("Running as administrator (ETW process network monitoring and SeDebugPrivilege enabled)")
                                          : KTMT("Running as a standard user; elevating unlocks full process command lines, service control, and ETW network monitoring"))
                    .child(
                        ktui::Button(elevated ? KTMT("Elevated (Admin)") : KTMT("Restart as administrator"))
                            .variant(elevated ? ktui::ButtonVariant::Subtle : ktui::ButtonVariant::Accent)
                            .disabled(elevated)
                            .on_click([&state]() {
                                save_ui_config(state);
                                relaunch_self_as_admin(state);
                            })
                    ),

                ktui::SettingsExpander(KTMT("About KTaskManager"))
                    .description(KTMT("v0.1.0 — 1:1 Windows 11 Task Manager replica (MSVC C++20 + KerneTile / KTUI v2.3)"))
                    .expanded(true)
                    .items({
                        ktui::SettingsCard(KTMT("Kernel architecture"))
                            .description(KTMT("Zero-exception / zero-RTTI logic kernel ktm_core + ETW kernel networking + DXGI/PDH/NT hardware collection"))
                            .is_nested(true),
                        ktui::SettingsCard(KTMT("Rendering engine"))
                            .description(KTMT("Powered by KerneTile & KTUI (Fluent 2 / Mica / 16×16 dirty-tile raster pipeline)"))
                            .is_nested(true)
                    })
            }
            .align_items(ktui::AlignItems::Stretch)
            .spacing(12.0f)
        }.padding(20.0f, 28.0f)
    };
}

} // namespace ktm::ui
