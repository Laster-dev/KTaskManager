#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/win_utils.hpp"

#if defined(_WIN32)
#include <Windows.h>
#include <objbase.h>
#endif
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unordered_map>

namespace ktm::ui {

namespace {

inline std::string lower_copy(const std::string& s) { return ktm::win::to_lower_ascii(s); }

std::string current_exe_utf8() {
#if defined(_WIN32)
    wchar_t buf[MAX_PATH]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return "KTaskManager.exe";
    }
    return ktm::win::wide_to_utf8(buf, static_cast<int>(len));
#else
    return "C:\\Tools\\KTaskManager-windows-x64.exe";
#endif
}

std::string escape_json_literal(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else out.push_back(c);
    }
    return out;
}

std::string build_mcp_config_json() {
    const std::string exe_escaped = escape_json_literal(current_exe_utf8());
    return std::string(
        "{\n"
        "  \"mcpServers\": {\n"
        "    \"ktaskmanager\": {\n"
        "      \"command\": \"") + exe_escaped + "\",\n"
        "      \"args\": [\"--mcp\"]\n"
        "    }\n"
        "  }\n"
        "}";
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
                    ord = ktm::win::compare_strings_native(a->app_name, b->app_name);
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
            if (ord == 0) return ktm::win::compare_strings_native(a->app_name, b->app_name) < 0;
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
            // Async: SRUM brings in hundreds of cold, rarely-run executables; extracting their icons
            // synchronously here (UI thread) froze the page for seconds on first open.
            (*state.app_history_row_icons)[aid] = resolve_row_icon_async(state.engine.icon_cache(), e->icon_path);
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
                .multi_select(false)
                .reserve_scrollbar_space(true)
                .columns({
                    ktui::DataGridColumn(KTMT("Name")).width(300.0f).sortable(true),
                    ktui::DataGridColumn(KTMT("CPU time")).width(120.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Network")).width(120.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Metered network")).width(140.0f).sortable(true).numeric(true),
                    ktui::DataGridColumn(KTMT("Tile updates")).width(120.0f).sortable(true).numeric(true)
                })
                .row_height(density_row_height(state))
                .tabular_nums(true)
                .style(RealIconDataGridStyle(state.app_history_row_icons))
                .context_menu_builder([reset_usage_history, visible_app_names](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                    std::string app_name;
                    if (ev.grid && ev.orig_row >= 0 &&
                        static_cast<size_t>(ev.orig_row) < ev.grid->rows().size() &&
                        !ev.grid->rows()[static_cast<size_t>(ev.orig_row)].empty()) {
                        app_name = ev.grid->rows()[static_cast<size_t>(ev.orig_row)][0];
                    } else if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < visible_app_names->size()) {
                        app_name = (*visible_app_names)[static_cast<size_t>(ev.vis_row)];
                    }
                    std::vector<ktui::MenuFlyoutItem> items;
                    if (!app_name.empty()) {
                        items.push_back(ktui::MenuFlyoutItem(KTMT("Search online"))
                            .svg(menu_icons::kSearch)
                            .on_click([app_name]() {
                                ktm::SystemController::search_online(app_name);
                            }));
                        items.push_back(ktui::MenuFlyoutItem::separator());
                    }
                    items.push_back(ktui::MenuFlyoutItem(KTMT("Delete usage history"))
                        .svg(menu_icons::kTrash)
                        .on_click(reset_usage_history));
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

namespace {

const char* startup_source_label(ktm::StartupSource s) noexcept {
    switch (s) {
        case ktm::StartupSource::RegistryCurrentUser:          return KTMT("Registry (Current User)");
        case ktm::StartupSource::RegistryLocalMachine:         return KTMT("Registry (System)");
        case ktm::StartupSource::RegistryLocalMachineWow64:    return KTMT("Registry (32-bit)");
        case ktm::StartupSource::RegistryCurrentUserRunOnce:   return KTMT("RunOnce (User)");
        case ktm::StartupSource::RegistryLocalMachineRunOnce:  return KTMT("RunOnce (System)");
        case ktm::StartupSource::RegistryLocalMachineWow64RunOnce: return KTMT("RunOnce (32-bit)");
        case ktm::StartupSource::PolicyRunCurrentUser:         return KTMT("Policy Run (User)");
        case ktm::StartupSource::PolicyRunLocalMachine:        return KTMT("Policy Run (System)");
        case ktm::StartupSource::StartupFolderCurrentUser:     return KTMT("User Startup Folder");
        case ktm::StartupSource::StartupFolderCommon:          return KTMT("Common Startup Folder");
        case ktm::StartupSource::PackagedApp:                  return KTMT("Store App (UWP)");
        case ktm::StartupSource::ScheduledTask:                return KTMT("Scheduled Task");
        case ktm::StartupSource::AutoStartService:             return KTMT("Auto-Start Service");
        case ktm::StartupSource::BootDriver:                   return KTMT("Kernel Driver");
        case ktm::StartupSource::Winlogon:                     return "Winlogon";
        case ktm::StartupSource::ImageFileExecution:           return KTMT("Image File Execution (IFEO)");
        case ktm::StartupSource::AppInitDll:                   return "AppInit DLL";
        case ktm::StartupSource::BootExecute:                  return "BootExecute";
    }
    return KTMT("Unknown");
}

ktm::StartupCategory startup_category_from_pivot(int idx) noexcept {
    switch (idx) {
        case 0: return ktm::StartupCategory::All;
        case 1: return ktm::StartupCategory::Logon;
        case 2: return ktm::StartupCategory::Packaged;
        case 3: return ktm::StartupCategory::ScheduledTasks;
        case 4: return ktm::StartupCategory::Services;
        case 5: return ktm::StartupCategory::Drivers;
        case 6: return ktm::StartupCategory::System;
        default: return ktm::StartupCategory::All;
    }
}

std::string startup_status_text(const ktm::StartupAppInfo& item) {
    if (!item.status_detail.empty()) return item.status_detail;
    return item.enabled ? KTMT("Enabled") : KTMT("Disabled");
}

std::string startup_location_text(const ktm::StartupAppInfo& item) {
    if (!item.target_path.empty()) return item.target_path;
    if (!item.command.empty()) return item.command;
    if (!item.location.empty()) return item.location;
    return item.id;
}

} // namespace

ktui::WidgetPtr build_startup_page(UiAppState& state) {
    auto format_count_meta = [](const UiAppState& st) -> std::string {
        const auto cat = startup_category_from_pivot(st.startup_pivot_idx.get());
        size_t total = 0;
        size_t enabled_cnt = 0;
        if (st.snapshot) {
            auto list = ktm::SnapshotQuery::query_startup_apps(*st.snapshot, st.search_query.get());
            for (const auto* item : list) {
                if (cat != ktm::StartupCategory::All && ktm::startup_category_of(item->source) != cat) {
                    continue;
                }
                ++total;
                if (item->enabled) ++enabled_cnt;
            }
        }
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), KTMT("Total %zu items (%zu enabled)"), total, enabled_cnt);
        return buf;
    };

    auto format_bios_meta = [](const UiAppState& st) -> std::string {
        if (!st.snapshot || st.snapshot->last_bios_time_ms == 0) {
            return KTMT("Last BIOS time: -");
        }
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), KTMT("Last BIOS time: %.1f s"),
                      static_cast<double>(st.snapshot->last_bios_time_ms) / 1000.0);
        return buf;
    };

    auto build_category_grid = [&state](ktm::StartupCategory cat) -> ktui::WidgetPtr {
        state.selected_startup_idx.set(-1);

        auto update_rows = [&state, cat](ktui::RenderDataGrid& grid) {
            if (!state.snapshot) return;
            auto all_list = ktm::SnapshotQuery::query_startup_apps(*state.snapshot, state.search_query.get());
            std::vector<const ktm::StartupAppInfo*> list;
            list.reserve(all_list.size());
            for (const auto* item : all_list) {
                if (cat == ktm::StartupCategory::All || ktm::startup_category_of(item->source) == cat) {
                    list.push_back(item);
                }
            }
            const int scol = grid.sorted_column();
            const auto sdir = grid.sort_direction();
            const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
            const int col = has_sort ? scol : 0;
            const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

            std::stable_sort(list.begin(), list.end(), [&](const ktm::StartupAppInfo* a, const ktm::StartupAppInfo* b) {
                int ord = 0;
                if (col == 0) {
                    ord = ktm::win::compare_strings_native(a->name, b->name);
                } else if (col == 1) {
                    ord = ktm::win::compare_strings_native(a->publisher, b->publisher);
                } else if (col == 2) {
                    ord = ktm::win::compare_strings_native(startup_source_label(a->source), startup_source_label(b->source));
                } else if (col == 3) {
                    ord = ktm::win::compare_strings_native(startup_status_text(*a), startup_status_text(*b));
                } else if (col == 4) {
                    ord = ktm::win::compare_strings_native(startup_location_text(*a), startup_location_text(*b));
                }
                if (ord == 0) return ktm::win::compare_strings_native(a->name, b->name) < 0;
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
                    startup_source_label(item->source),
                    startup_status_text(*item),
                    startup_location_text(*item)
                });
                r.id(std::move(sid));
                r.icon_svg("M0 0");
                rows.push_back(std::move(r));
            }
            grid.set_tree_rows(std::move(rows));
        };

        return ktui::DataGrid()
            .multi_select(false)
            .reserve_scrollbar_space(true)
            .columns({
                ktui::DataGridColumn(KTMT("Name")).width(230.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Publisher")).width(165.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Type")).width(120.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(95.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Location / identifier")).width(340.0f).sortable(true)
            })
            .row_height(density_row_height(state))
            .style(RealIconDataGridStyle(state.startup_row_icons))
            .on_row_selected([&state](size_t idx) {
                state.selected_startup_idx.set(static_cast<int>(idx));
            })
            .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                if (ev.vis_row < 0) return {};
                ktm::StartupAppInfo item{};
                bool found = false;
                if (ev.grid && ev.orig_row >= 0 &&
                    static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                    const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                    if (rid.rfind("st:", 0) == 0) {
                        const std::string want_id = rid.substr(3);
                        for (size_t i = 0; i < state.startup_sorted_items.size(); ++i) {
                            if (state.startup_sorted_items[i].id == want_id) {
                                item = state.startup_sorted_items[i];
                                state.selected_startup_idx.set(static_cast<int>(i));
                                found = true;
                                break;
                            }
                        }
                    }
                }
                if (!found) {
                    if (static_cast<size_t>(ev.vis_row) >= state.startup_sorted_items.size()) return {};
                    item = state.startup_sorted_items[static_cast<size_t>(ev.vis_row)];
                    state.selected_startup_idx.set(ev.vis_row);
                }
                std::string target = item.target_path;
                std::string name = item.name;
                std::string copy_text = !item.command.empty() ? item.command : startup_location_text(item);
                const bool can_enable = item.can_toggle && !item.enabled;
                const bool can_disable = item.can_toggle && item.enabled;
                auto toggle_item = [&state, item](bool enable) {
                    auto st = ktm::StartupController::set_startup_enabled(item, enable);
                    notify_status(enable ? KTMT("Enable startup item") : KTMT("Disable startup item"), st);
                    if (st.ok()) {
                        state.engine.invalidate_startup_cache();
                    }
                };
                return {
                    ktui::MenuFlyoutItem(KTMT("Enable"))
                        .svg(menu_icons::kPlay)
                        .disabled(!can_enable)
                        .on_click([toggle_item]() { toggle_item(true); }),
                    ktui::MenuFlyoutItem(KTMT("Disable"))
                        .svg(menu_icons::kDisable)
                        .disabled(!can_disable)
                        .on_click([toggle_item]() { toggle_item(false); }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Open file location"))
                        .svg(menu_icons::kFolderOpen)
                        .disabled(target.empty())
                        .on_click([target]() {
                            notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(target));
                        }),
                    ktui::MenuFlyoutItem(KTMT("Copy command / path"))
                        .svg(menu_icons::kCopy)
                        .disabled(copy_text.empty())
                        .on_click([copy_text]() {
                            copy_text_to_clipboard(copy_text);
                            ktui::Toast(KTMT("Copied to clipboard")).title(KTMT("Startup apps")).severity(ktui::ToastSeverity::Success).show();
                        }),
                    ktui::MenuFlyoutItem(KTMT("Search online"))
                        .svg(menu_icons::kSearch)
                        .on_click([name]() {
                            ktm::SystemController::search_online(name);
                        }),
                    ktui::MenuFlyoutItem(KTMT("Properties"))
                        .svg(menu_icons::kInfo)
                        .disabled(target.empty())
                        .on_click([target]() {
                            notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(target));
                        }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Delete"))
                        .svg(menu_icons::kTrash)
                        .disabled(!item.can_delete)
                        .on_click([&state, item]() {
                            ktui::ContentDialog(KTMT("Delete startup item"))
                                .content(KTMT("Permanently delete startup item “") + item.name + KTMT("”? This cannot be undone."))
                                .primary_button(KTMT("Delete"))
                                .close_button(KTMT("Cancel"))
                                .on_result([&state, item](ktui::ContentDialogResult res) {
                                    if (res == ktui::ContentDialogResult::Primary) {
                                        auto st = ktm::StartupController::delete_startup_entry(item);
                                        notify_status(KTMT("Delete startup item"), st);
                                        if (st.ok()) {
                                            state.engine.invalidate_startup_cache();
                                        }
                                    }
                                })
                                .show();
                        })
                };
            })
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
            .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); });
    };

    return ktui::Box {
        ktui::VStack {
            ktui::Box {
                ktui::HStack {
                    ktui::Text(format_count_meta(state))
                        .font_size(12.0f)
                        .tabular_nums(true)
                        .color(ktui::ThemeContext::current().colors.text_secondary)
                        .bind(state.rev, [&state, format_count_meta](ktui::RenderText& t, uint64_t) {
                            t.set_text(format_count_meta(state));
                        })
                        .bind(state.startup_pivot_idx, [&state, format_count_meta](ktui::RenderText& t, int) {
                            t.set_text(format_count_meta(state));
                        })
                        .bind(state.search_query, [&state, format_count_meta](ktui::RenderText& t, const std::string&) {
                            t.set_text(format_count_meta(state));
                        }),
                    ktui::Spacer(),
                    ktui::Text(format_bios_meta(state))
                        .font_size(12.0f)
                        .tabular_nums(true)
                        .color(ktui::ThemeContext::current().colors.text_secondary)
                        .bind(state.rev, [&state, format_bios_meta](ktui::RenderText& t, uint64_t) {
                            t.set_text(format_bios_meta(state));
                        })
                }
                .align_items(ktui::AlignItems::Center)
            }
            .padding(2.0f, 4.0f, 2.0f, 4.0f),

            ktui::Expanded {
                ktui::Pivot {
                    ktui::PivotItem(KTMT("All")),
                    ktui::PivotItem(KTMT("Logon apps")),
                    ktui::PivotItem(KTMT("Store apps")),
                    ktui::PivotItem(KTMT("Scheduled tasks")),
                    ktui::PivotItem(KTMT("Auto-start services")),
                    ktui::PivotItem(KTMT("Drivers")),
                    ktui::PivotItem(KTMT("System boot"))
                }
                .selected_index(state.startup_pivot_idx.get())
                .font_size(14.0f)
                .item_spacing(4.0f)
                .show_divider(true)
                .overflow_mode(ktui::PivotOverflowMode::Scroll)
                .bind_two_way(state.startup_pivot_idx)
                .content_builder([build_category_grid](int idx) -> ktui::WidgetPtr {
                    return build_category_grid(startup_category_from_pivot(idx));
                })
            }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(2.0f)
    }
    .padding(6.0f, 12.0f, 8.0f, 12.0f);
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
        double max_gpu = 0.0;
        for (const auto& g : perf.gpus) {
            if (g.overall_utilization > max_gpu) max_gpu = g.overall_utilization;
        }
        grid.update_column_summary(6, fmt_percent(max_gpu, 0));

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
        state.user_row_avatars->clear();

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
                fmt_net_mbps(u.network_bytes_per_sec * 8.0),
                fmt_percent(u.gpu_percent),
                u.gpu_engine
            });
            urow.id("usr:" + std::to_string(u.session_id));
            urow.is_expanded(expanded);
            urow.icon_svg("M0 0"); // reserve the icon slot for the round account picture
            urow.cell_meta({
                ktui::DataGridCellMeta{},
                ktui::DataGridCellMeta{},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.cpu_percent)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u_mem_pct * 2.0)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.disk_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)},
                ktui::DataGridCellMeta{.heat = heat_from_percent(u.gpu_percent)},
                ktui::DataGridCellMeta{}
            });
            (*state.user_row_avatars)["usr:" + std::to_string(u.session_id)] =
                resolve_user_avatar(state.engine.icon_cache(), u.avatar_path, 32);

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
                    ord = ktm::win::compare_strings_native(a->display_name, b->display_name);
                } else if (col == 2) {
                    ord = (a->cpu_percent < b->cpu_percent) ? -1 : ((a->cpu_percent > b->cpu_percent) ? 1 : 0);
                } else if (col == 3) {
                    ord = (a->private_working_set_bytes < b->private_working_set_bytes)
                              ? -1
                              : ((a->private_working_set_bytes > b->private_working_set_bytes) ? 1 : 0);
                } else if (col == 4) {
                    ord = (a->disk_io_bytes_per_sec < b->disk_io_bytes_per_sec)
                              ? -1
                              : ((a->disk_io_bytes_per_sec > b->disk_io_bytes_per_sec) ? 1 : 0);
                } else if (col == 5) {
                    ord = (a->network_bytes_per_sec < b->network_bytes_per_sec)
                              ? -1
                              : ((a->network_bytes_per_sec > b->network_bytes_per_sec) ? 1 : 0);
                } else if (col == 6) {
                    ord = (a->gpu_percent < b->gpu_percent) ? -1 : ((a->gpu_percent > b->gpu_percent) ? 1 : 0);
                } else if (col == 7) {
                    ord = ktm::win::compare_strings_native(a->gpu_engine, b->gpu_engine);
                }
                // Task Manager's TmListSorter::CompareWorker returns 0 on ties, so equal
                // names keep the insertion order instead of being re-ordered by PID.
                if (ord == 0) return false;
                return desc ? (ord > 0) : (ord < 0);
            });

            std::vector<ktui::DataGridRow> children;
            children.reserve(u_procs.size());
            for (const auto* p : u_procs) {
                double pm_pct = (perf.memory.total_physical_bytes > 0)
                                    ? (static_cast<double>(p->private_working_set_bytes) * 100.0 /
                                       static_cast<double>(perf.memory.total_physical_bytes))
                                    : 0.0;
                ktui::DataGridRow crow({
                    p->display_name,
                    "",
                    fmt_percent(p->cpu_percent),
                    fmt_bytes(p->private_working_set_bytes),
                    fmt_rate_mb(p->disk_io_bytes_per_sec),
                    fmt_net_mbps(p->network_bytes_per_sec * 8.0),
                    fmt_percent(p->gpu_percent),
                    p->gpu_engine
                });
                std::string uid = "up:" + std::to_string(p->pid);
                crow.id(uid);
                crow.icon_svg("M0 0");
                (*state.user_row_icons)[uid] = resolve_row_icon(state.engine.icon_cache(), p->image_path);
                crow.cell_meta({
                    unsigned_binary_name_cell_meta(state, p->image_path),
                    process_status_cell_meta(p->status, p->is_efficiency_mode, false),
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->cpu_percent)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(pm_pct * 2.5)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->disk_io_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(p->gpu_percent)},
                    ktui::DataGridCellMeta{}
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
        .multi_select(false)
        .reserve_scrollbar_space(true)
            .columns({
                ktui::DataGridColumn(KTMT("Users")).width(260.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(106.0f).sortable(true),
                ktui::DataGridColumn("CPU").summary("0%").width(90.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Memory")).summary("0%").width(115.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Disk")).summary("0%").width(105.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Network")).summary("0%").width(105.0f).sortable(true).numeric(true),
                ktui::DataGridColumn("GPU").summary("0%").width(78.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("GPU engine")).width(118.0f).sortable(true)
            })
            .row_height(density_row_height(state))
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.user_row_icons, state.user_row_avatars))
            .on_row_selected([&state](size_t idx) { state.selected_user_idx.set(static_cast<int>(idx)); })
            .on_row_expanded([&state](const std::string& row_id, bool expanded) {
                if (row_id.rfind("usr:", 0) == 0) {
                    uint32_t sid = static_cast<uint32_t>(std::strtoul(row_id.c_str() + 4, nullptr, 10));
                    if (expanded) state.collapsed_users.erase(sid);
                    else state.collapsed_users.insert(sid);
                }
            })
            .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                if (ev.vis_row < 0) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Manage user accounts"))
                            .svg(menu_icons::kUsers)
                            .on_click([]() {
                                auto st = ktm::SystemController::run_new_task("control.exe", "userpasswords", false);
                                notify_status(KTMT("Manage user accounts"), st);
                            })
                    };
                }
                uint32_t pid = 0;
                uint32_t sid = 0;
                bool resolved = false;
                if (ev.grid && ev.orig_row >= 0 &&
                    static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                    const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                    if (rid.rfind("usr:", 0) == 0) {
                        pid = 0;
                        sid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10));
                        resolved = true;
                    } else if (rid.rfind("up:", 0) == 0) {
                        pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 3, nullptr, 10));
                        resolved = true;
                    }
                }
                if (!resolved) {
                    if (static_cast<size_t>(ev.vis_row) >= state.user_row_pids.size()) {
                        return {
                            ktui::MenuFlyoutItem(KTMT("Manage user accounts"))
                                .svg(menu_icons::kUsers)
                                .on_click([]() {
                                    auto st = ktm::SystemController::run_new_task("control.exe", "userpasswords", false);
                                    notify_status(KTMT("Manage user accounts"), st);
                                })
                        };
                    }
                    pid = state.user_row_pids[static_cast<size_t>(ev.vis_row)];
                    sid = state.user_row_sessions[static_cast<size_t>(ev.vis_row)];
                }
                state.selected_user_idx.set(ev.vis_row);
                if (pid == 0) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Disconnect"))
                            .svg(menu_icons::kDisconnect)
                            .on_click([sid]() {
                                notify_status(KTMT("Disconnect user session"), ktm::UserController::disconnect_session(sid));
                            }),
                        ktui::MenuFlyoutItem(KTMT("Sign out"))
                            .svg(menu_icons::kSignOut)
                            .on_click([sid]() {
                                notify_status(KTMT("Sign out user session"), ktm::UserController::logoff_session(sid));
                            }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Manage user accounts"))
                            .svg(menu_icons::kUsers)
                            .on_click([]() {
                                auto st = ktm::SystemController::run_new_task("control.exe", "userpasswords", false);
                                notify_status(KTMT("Manage user accounts"), st);
                            })
                    };
                }
                const auto* proc = state.snapshot ? ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid) : nullptr;
                std::string ppath = proc ? proc->image_path : "";
                bool is_eff = proc ? proc->is_efficiency_mode : false;
                bool is_suspended = (proc && proc->status == ktm::ProcessStatus::Suspended);
                return {
                    ktui::MenuFlyoutItem(KTMT("End task"))
                        .svg(menu_icons::kEndTask)
                        .on_click([pid]() {
                            notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
                        }),
                    is_suspended
                        ? ktui::MenuFlyoutItem(KTMT("Resume process"))
                            .svg(menu_icons::kPlay)
                            .on_click([pid]() {
                                notify_status(KTMT("Resume process"), ktm::ProcessController::resume_process(pid));
                            })
                        : ktui::MenuFlyoutItem(KTMT("Suspend process"))
                            .svg(menu_icons::kPause)
                            .on_click([pid]() {
                                notify_status(KTMT("Suspend process"), ktm::ProcessController::suspend_process(pid));
                            }),
                    make_proc_efficiency_item(pid, is_eff),
                    make_proc_priority_cores_item(
                        state, pid, proc ? proc->priority : ktm::ProcessPriority::Unknown),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
                        .svg(menu_icons::kInspector)
                        .on_click([&state, pid]() {
                            show_process_inspector_dialog(state, pid);
                        }),
                    ktui::MenuFlyoutItem::separator(),
                    make_proc_go_to_details_item(state, pid),
                    make_proc_open_location_item(ppath),
                    make_proc_copy_item(proc, pid),
                    ktui::MenuFlyoutItem::separator(),
                    make_proc_properties_item(ppath)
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
#if defined(_WIN32)
            wchar_t sys_dir[MAX_PATH]{};
            const UINT len = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                std::wstring full(sys_dir, len);
                if (!full.empty() && full.back() != L'\\') full += L'\\';
                full += L"filemgmt.dll";
                std::string u8 = ktm::win::wide_to_utf8(full);
                if (!u8.empty()) return u8;
            }
#endif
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

    return ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
            .columns({
                ktui::DataGridColumn(KTMT("Name")).width(180.0f).sortable(true),
                ktui::DataGridColumn("PID").width(76.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Description")).width(320.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Status")).width(96.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Group")).width(160.0f).sortable(true)
            })
            .row_height(density_row_height(state))
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.service_row_icons))
            .on_row_selected([&state](size_t idx) { state.selected_service_idx.set(static_cast<int>(idx)); })
            .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                if (ev.vis_row < 0) {
                    return {
                        ktui::MenuFlyoutItem(KTMT("Open services"))
                            .svg(menu_icons::kServices)
                            .on_click([]() {
                                ktm::SystemController::open_services_mmc();
                            })
                    };
                }
                std::string sname;
                uint32_t spid = 0;
                if (ev.grid && ev.orig_row >= 0 &&
                    static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                    const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                    if (rid.rfind("svc:", 0) == 0) {
                        sname = rid.substr(4);
                        for (size_t i = 0; i < state.service_row_names.size(); ++i) {
                            if (state.service_row_names[i] == sname) {
                                spid = state.service_row_pids[i];
                                state.selected_service_idx.set(static_cast<int>(i));
                                break;
                            }
                        }
                    }
                }
                if (sname.empty()) {
                    if (static_cast<size_t>(ev.vis_row) >= state.service_row_names.size()) {
                        return {
                            ktui::MenuFlyoutItem(KTMT("Open services"))
                                .svg(menu_icons::kServices)
                                .on_click([]() {
                                    ktm::SystemController::open_services_mmc();
                                })
                        };
                    }
                    sname = state.service_row_names[static_cast<size_t>(ev.vis_row)];
                    spid = state.service_row_pids[static_cast<size_t>(ev.vis_row)];
                    state.selected_service_idx.set(ev.vis_row);
                }
                auto run_svc = [sname](int kind) {
                    if (kind == 0) notify_status(KTMT("Start service ") + sname, ktm::ServiceController::start_service(sname));
                    else if (kind == 1) notify_status(KTMT("Stop service ") + sname, ktm::ServiceController::stop_service(sname));
                    else if (kind == 2) notify_status(KTMT("Restart service ") + sname, ktm::ServiceController::restart_service(sname));
                };
                auto startup_type_item = [sname](const char* label, ktm::ServiceStartupType type) {
                    return ktui::MenuFlyoutItem(label).on_click([sname, type]() {
                        notify_status(KTMT("Set startup type"), ktm::ServiceController::set_startup_type(sname, type));
                    });
                };
                return {
                    ktui::MenuFlyoutItem(KTMT("Start"))
                        .svg(menu_icons::kPlay)
                        .on_click([run_svc]() { run_svc(0); }),
                    ktui::MenuFlyoutItem(KTMT("Stop"))
                        .svg(menu_icons::kStop)
                        .on_click([run_svc]() { run_svc(1); }),
                    ktui::MenuFlyoutItem(KTMT("Restart"))
                        .svg(menu_icons::kRestart)
                        .on_click([run_svc]() { run_svc(2); }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Startup type"))
                        .svg(menu_icons::kPriority)
                        .sub_items({
                            startup_type_item(KTMT("Automatic"), ktm::ServiceStartupType::Automatic),
                            startup_type_item(KTMT("Automatic (delayed)"), ktm::ServiceStartupType::AutomaticDelayed),
                            startup_type_item(KTMT("Manual"), ktm::ServiceStartupType::Manual),
                            startup_type_item(KTMT("Disable"), ktm::ServiceStartupType::Disabled)
                        }),
                    make_proc_go_to_details_item(state, spid),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Open services"))
                        .svg(menu_icons::kServices)
                        .on_click([]() {
                            ktm::SystemController::open_services_mmc();
                        }),
                    ktui::MenuFlyoutItem(KTMT("Search online"))
                        .svg(menu_icons::kSearch)
                        .on_click([sname]() {
                            ktm::SystemController::search_online(sname);
                        })
                };
            })
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
            .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); });
}

// ==================== 5. File Lock Inspector ("file_lock") ====================

ktui::WidgetPtr build_file_lock_page(UiAppState& state) {
    auto update_rows = [&state](ktui::RenderDataGrid& grid) {
        std::vector<ktui::DataGridRow> rows;
        rows.reserve(state.file_lock_pids.size());
        auto& icons = *state.file_lock_row_icons;
        icons.clear();

        for (uint32_t pid : state.file_lock_pids) {
            const auto* p = state.snapshot ? ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid) : nullptr;
            std::string pname = p ? p->name : (std::string(KTMT("Process #")) + std::to_string(pid));
            std::string pstatus = p ? proc_status_label(p->status) : KTMT("Running");
            std::string puser = p ? p->user_name : "-";
            std::string ppath = p ? p->image_path : "";

            std::string row_key = "fl_" + std::to_string(pid);
            if (p && !ppath.empty()) {
                icons[row_key] = resolve_row_icon(state.engine.icon_cache(), ppath);
            }

            ktui::DataGridRow row({
                pname,
                std::to_string(pid),
                pstatus,
                puser,
                ppath.empty() ? "-" : ppath
            });
            row.id(std::move(row_key));
            row.icon_svg("M0 0");
            rows.push_back(std::move(row));
        }

        grid.set_tree_rows(std::move(rows));
    };

    if (state.file_lock_status.get().empty()) {
        state.file_lock_status.set(KTMT("Drag a file into this window to inspect immediately, or click \"Browse...\" to select"));
    }

    auto toolbar = ktui::VStack {
        ktui::VStack {
            ktui::Text(KTMT("File lock inspector"))
                .font_size(20.0f)
                .font_weight(ktui::FontWeight::SemiBold),
            ktui::Text(KTMT("Quickly find processes locking a file via Windows Restart Manager. Supports drag-and-drop or browsing (including in-use files)."))
                .font_size(12.5f)
                .role(ktui::TextRole::Secondary)
        }
        .align_items(ktui::AlignItems::FlexStart)
        .spacing(4.0f),

        ktui::HStack {
            ktui::Expanded {
                ktui::TextBox()
                    .placeholder(KTMT("Drag a file here to inspect immediately, or enter/paste a file path and press Enter"))
                    .bind_two_way(state.file_lock_path)
                    .on_submit([&state](const std::string& p) {
                        run_file_lock_check(state, p);
                    })
            },
            ktui::Tooltip(
                KTMT("Browse..."),
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Standard)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kFolderOpen)
                    .image_size(14.0f)
                    .height(30.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .corner_radius(6.0f)
                    .on_click([&state]() {
                        ktui::FileDialogOptions opt;
                        opt.title = KTMT("Select a file to check for locking processes");
                        opt.filters = {{KTMT("All files (*.*)"), "*.*"}};
                        opt.allow_in_use_files = true;
                        if (state.window && state.window->platform_window()) {
                            opt.owner_window_handle = state.window->platform_window()->get_native_handle();
                        }
                        ktui::FileDialog::open_file(opt, [&state](const ktui::FileDialogResult& res) {
                            if (!res.accepted) return;
                            const std::string path = res.first_path();
                            if (!path.empty()) {
                                run_file_lock_check(state, path);
                            }
                        });
                    })
            ),
            ktui::Tooltip(
                KTMT("Check now"),
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Accent)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kSearch)
                    .image_size(14.0f)
                    .height(30.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .corner_radius(6.0f)
                    .on_click([&state]() {
                        run_file_lock_check(state, state.file_lock_path.get());
                    })
            ),
            ktui::Tooltip(
                KTMT("Clear"),
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Subtle)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kTrash)
                    .image_size(14.0f)
                    .height(30.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .corner_radius(6.0f)
                    .on_click([&state]() {
                        run_file_lock_check(state, "");
                    })
            )
        }
        .align_items(ktui::AlignItems::Center)
        .spacing(6.0f),

        ktui::HStack {
            ktui::Expanded {
                ktui::Text(state.file_lock_status.get())
                    .font_size(12.5f)
                    .role(ktui::TextRole::Secondary)
                    .bind(state.file_lock_status, [](ktui::RenderText& t, const std::string& s) {
                        t.set_text(s);
                    })
            },
            ktui::Tooltip(
                KTMT("Process details"),
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Subtle)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kInspector)
                    .image_size(14.0f)
                    .height(30.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .corner_radius(6.0f)
                    .disabled(state.selected_file_lock_pid.get() == 0)
                    .bind(state.selected_file_lock_pid, [](ktui::RenderButton& b, uint32_t pid) {
                        b.set_disabled(pid == 0);
                    })
                    .on_click([&state]() {
                        const uint32_t pid = state.selected_file_lock_pid.get();
                        if (pid != 0) show_process_inspector_dialog(state, pid);
                    })
            ),
            ktui::Tooltip(
                KTMT("End locking process"),
                ktui::Button("")
                    .variant(ktui::ButtonVariant::Standard)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kEndTask)
                    .image_size(14.0f)
                    .height(30.0f)
                    .padding(ktui::EdgeInsets(0.0f, 8.0f))
                    .corner_radius(6.0f)
                    .disabled(state.selected_file_lock_pid.get() == 0)
                    .bind(state.selected_file_lock_pid, [](ktui::RenderButton& b, uint32_t pid) {
                        b.set_disabled(pid == 0);
                    })
                    .on_click([&state]() {
                        const uint32_t pid = state.selected_file_lock_pid.get();
                        if (pid == 0) return;
                        auto st = ktm::ProcessController::terminate_process(pid);
                        notify_status(KTMT("End locking process"), st);
                        if (st.ok() && !state.file_lock_path.get().empty()) {
                            run_file_lock_check(state, state.file_lock_path.get());
                        }
                    })
            )
        }
        .align_items(ktui::AlignItems::Center)
        .spacing(6.0f)
    }
    .align_items(ktui::AlignItems::Stretch)
    .spacing(10.0f);

    auto grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns({
            ktui::DataGridColumn(KTMT("Process name")).width(220.0f).sortable(false),
            ktui::DataGridColumn("PID").width(80.0f).sortable(false).numeric(true),
            ktui::DataGridColumn(KTMT("Status")).width(90.0f).sortable(false),
            ktui::DataGridColumn(KTMT("User name")).width(140.0f).sortable(false),
            ktui::DataGridColumn(KTMT("Executable path")).width(380.0f).sortable(false)
        })
        .row_height(density_row_height(state))
        .tabular_nums(true)
        .style(RealIconDataGridStyle(state.file_lock_row_icons))
        .on_row_selected([&state](size_t row_idx) {
            if (row_idx < state.file_lock_pids.size()) {
                state.selected_file_lock_pid.set(state.file_lock_pids[row_idx]);
            } else {
                state.selected_file_lock_pid.set(0);
            }
        })
        .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            const int row_idx = ev.vis_row;
            if (row_idx < 0 || static_cast<size_t>(row_idx) >= state.file_lock_pids.size()) {
                return {};
            }
            const uint32_t pid = state.file_lock_pids[static_cast<size_t>(row_idx)];
            state.selected_file_lock_pid.set(pid);
            const auto* p = state.snapshot ? ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid) : nullptr;
            const std::string exe_path = p ? p->image_path : "";
            const bool has_path = !exe_path.empty();

            return {
                ktui::MenuFlyoutItem(KTMT("End task"))
                    .svg(menu_icons::kEndTask)
                    .on_click([&state, pid]() {
                        auto st = ktm::ProcessController::terminate_process(pid);
                        notify_status(KTMT("End locking process"), st);
                        if (st.ok() && !state.file_lock_path.get().empty()) {
                            run_file_lock_check(state, state.file_lock_path.get());
                        }
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
                    .svg(menu_icons::kInspector)
                    .on_click([&state, pid]() {
                        show_process_inspector_dialog(state, pid);
                    }),
                ktui::MenuFlyoutItem(KTMT("Go to details"))
                    .svg(menu_icons::kGoTo)
                    .on_click([&state, pid]() {
                        state.selected_detail_pid.set(pid);
                        state.pending_select_detail_pid = pid;
                        state.nav_selected.set("details");
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Open file location"))
                    .svg(menu_icons::kFolderOpen)
                    .disabled(!has_path)
                    .on_click([exe_path]() {
                        notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(exe_path));
                    }),
                ktui::MenuFlyoutItem(KTMT("Properties"))
                    .svg(menu_icons::kInfo)
                    .disabled(!has_path)
                    .on_click([exe_path]() {
                        notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(exe_path));
                    })
            };
        })
        .bind(state.file_lock_rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
        .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); });

    return ktui::Box {
        ktui::VStack {
            std::move(toolbar),
            ktui::Expanded { std::move(grid) }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(12.0f)
    }
    .padding(16.0f, 20.0f);
}

// ==================== 6. Settings ("__settings__") ====================

namespace {

ktui::Color perf_rgb_to_ktcolor(uint32_t rgb) noexcept {
    return ktui::Color{
        static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(rgb & 0xFFu) / 255.0f,
        1.0f
    };
}

std::string format_hex_rgb_str(uint32_t rgb) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%06X", static_cast<unsigned>(rgb & 0xFFFFFFu));
    return buf;
}

bool parse_hex_rgb_str(const std::string& in, uint32_t& out) {
    std::string s = in;
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    s = s.substr(a, b - a);
    if (s.rfind("#", 0) == 0) s = s.substr(1);
    else if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0) s = s.substr(2);
    if (s.size() == 3) {
        std::string full;
        full.reserve(6);
        for (char c : s) { full += c; full += c; }
        s = std::move(full);
    }
    if (s.size() != 6) return false;
    for (char c : s) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    char* endp = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &endp, 16);
    if (!endp || *endp != '\0') return false;
    out = static_cast<uint32_t>(v & 0xFFFFFFu);
    return true;
}

const char* const kPerfColorSlotTitleKeys[kPerfColorCount] = {
    "CPU curve", "Memory curve", "Disk curve", "Network curve",
    "GPU curve", "NPU curve", "Battery curve", "Bluetooth curve"
};

void show_perf_color_picker_dialog(UiAppState& state, int slot, const char* title_key) {
    if (slot < 0 || slot >= kPerfColorCount) return;
    const uint32_t initial = state.perf_colors[static_cast<size_t>(slot)];
    auto cur_rgb = std::make_shared<ktui::State<uint32_t>>(initial);
    auto hex_text = std::make_shared<ktui::State<std::string>>(format_hex_rgb_str(initial));

    static constexpr uint32_t kPalette[16] = {
        0x117DBB, 0x0078D4, 0x4D9A06, 0x52B748, 0x008575, 0x00B7C3, 0x8B12AE, 0x9B4DCA,
        0xA74F01, 0xE89B3C, 0xE81123, 0xD13438, 0xFF4081, 0x0082FC, 0x647687, 0xF2C811
    };

    std::vector<ktui::WidgetPtr> palette_rows;
    for (int row = 0; row < 2; ++row) {
        std::vector<ktui::WidgetPtr> swatches;
        for (int col = 0; col < 8; ++col) {
            const uint32_t c = kPalette[row * 8 + col];
            swatches.push_back(
                ktui::Box()
                    .width(32.0f)
                    .height(26.0f)
                    .corner_radius(5.0f)
                    .background_color(perf_rgb_to_ktcolor(c))
                    .border_color(ktui::Color{0.5f, 0.5f, 0.5f, 0.45f})
                    .border_width(1.0f)
                    .on_click([cur_rgb, hex_text, c]() {
                        cur_rgb->set(c);
                        hex_text->set(format_hex_rgb_str(c));
                    }));
        }
        palette_rows.push_back(ktui::HStack(std::move(swatches)).spacing(6.0f));
    }

    ktui::WidgetPtr body = ktui::VStack {
        ktui::HStack {
            ktui::Box()
                .width(64.0f)
                .height(42.0f)
                .corner_radius(8.0f)
                .background_color(perf_rgb_to_ktcolor(initial))
                .border_color(ktui::Color{0.5f, 0.5f, 0.5f, 0.45f})
                .border_width(1.0f)
                .bind(*cur_rgb, [](ktui::RenderDecoratedBox& b, uint32_t c) {
                    b.set_background_color(perf_rgb_to_ktcolor(c));
                }),
            ktui::Text(format_hex_rgb_str(initial))
                .font_size(15.0f)
                .font_weight(ktui::FontWeight::SemiBold)
                .tabular_nums(true)
                .bind(*cur_rgb, [](ktui::RenderText& t, uint32_t c) {
                    t.set_text(format_hex_rgb_str(c));
                })
        }
        .spacing(12.0f)
        .align_items(ktui::AlignItems::Center),

        ktui::Text(KTMT("Choose a preset swatch or enter a custom hex color such as #117DBB"))
            .font_size(12.0f)
            .role(ktui::TextRole::Secondary)
            .overflow(ktui::TextOverflow::Wrap),

        palette_rows[0],
        palette_rows[1],

        ktui::HStack {
            ktui::Expanded {
                ktui::TextBox()
                    .placeholder("#117DBB")
                    .bind_two_way(*hex_text)
            },
            ktui::Button(KTMT("Apply hex"))
                .variant(ktui::ButtonVariant::Standard)
                .on_click([cur_rgb, hex_text]() {
                    uint32_t parsed = 0;
                    if (parse_hex_rgb_str(hex_text->get(), parsed)) {
                        cur_rgb->set(parsed);
                        hex_text->set(format_hex_rgb_str(parsed));
                    }
                })
        }
        .spacing(8.0f)
        .align_items(ktui::AlignItems::Center)
    }
    .spacing(10.0f)
    .align_items(ktui::AlignItems::Stretch);

    ktui::ContentDialog(KTMT(title_key))
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .close_button(KTMT("Cancel"))
        .width(450.0f)
        .on_result([&state, slot, cur_rgb, hex_text](ktui::ContentDialogResult res) {
            if (res != ktui::ContentDialogResult::Primary) return;
            uint32_t final_c = cur_rgb->get();
            uint32_t hex_c = 0;
            if (parse_hex_rgb_str(hex_text->get(), hex_c)) final_c = hex_c;
            state.perf_colors[static_cast<size_t>(slot)] = final_c & 0xFFFFFFu;
            set_perf_metric_colors(state.perf_colors);
            clear_chart_inspect(state);
            save_ui_config(state);
            if (state.rebuild_ui) state.rebuild_ui();
        })
        .show();
}

} // namespace

ktui::WidgetPtr build_settings_page(UiAppState& state) {
    const bool elevated = ktm::SystemController::is_elevated();

    ensure_system_fonts(state);

    auto wrap_tab = [](std::vector<ktui::WidgetPtr> cards) -> ktui::WidgetPtr {
        return ktui::ScrollView {
            ktui::Box {
                ktui::VStack(std::move(cards))
                    .align_items(ktui::AlignItems::Stretch)
                    .spacing(10.0f)
            }
            .padding(14.0f, 24.0f)
        }.reserve_scrollbar_space(true).feather(true, 12.0f);
    };

    static constexpr float kSettingsControlWidth = 240.0f;
    auto make_combo_card = [&state](const char* title_key, const char* desc_key,
                                    std::vector<ktui::ComboBoxItem> items,
                                    ktui::State<int>& bound,
                                    auto&& on_changed) -> ktui::WidgetPtr {
        UiAppState* st = &state;
        return ktui::SettingsCard(KTMT(title_key))
            .description(KTMT(desc_key))
            .child(
                ktui::ComboBox(std::move(items))
                    .selected_index(bound.get())
                    .width(kSettingsControlWidth)
                    .on_change([st, on_changed = std::forward<decltype(on_changed)>(on_changed)](int idx, const std::string&) {
                        UiAppState* const app_state = st;
                        if constexpr (!std::is_same_v<std::decay_t<decltype(on_changed)>, std::nullptr_t>) {
                            on_changed(idx);
                        }
                        save_ui_config(*app_state);
                    })
                    .bind_two_way(bound)
            );
    };
    auto make_toggle_card = [&state](const char* title_key, const char* desc_key,
                                     ktui::State<bool>& bound,
                                     auto&& on_changed) -> ktui::WidgetPtr {
        UiAppState* st = &state;
        return ktui::SettingsCard(KTMT(title_key))
            .description(KTMT(desc_key))
            .child(
                ktui::ToggleSwitch()
                    .checked(bound.get())
                    .on_change([st, on_changed = std::forward<decltype(on_changed)>(on_changed)](bool on) {
                        UiAppState* const app_state = st;
                        if constexpr (!std::is_same_v<std::decay_t<decltype(on_changed)>, std::nullptr_t>) {
                            on_changed(on);
                        }
                        save_ui_config(*app_state);
                    })
                    .bind_two_way(bound)
            );
    };
    auto make_simple_toggle_card = [&state](const char* title_key, const char* desc_key,
                                            ktui::State<bool>& bound) -> ktui::WidgetPtr {
        return ktui::SettingsCard(KTMT(title_key))
            .description(KTMT(desc_key))
            .child(
                ktui::ToggleSwitch()
                    .checked(bound.get())
                    .on_change([&state](bool) { save_ui_config(state); })
                    .bind_two_way(bound)
            );
    };
    auto build_appearance_tab = [&state, wrap_tab, make_combo_card]() -> ktui::WidgetPtr {
        const bool hw_active = state.window && state.window->is_hardware_accelerated();
        const std::string hw_desc = hw_active
            ? KTMT("Improves UI smoothness, but increases memory usage (currently running: DirectX 11 hardware acceleration)")
            : KTMT("Improves UI smoothness, but increases memory usage (off by default; currently running: CPU software rendering)");

        std::vector<ktui::ComboBoxItem> language_items;
        language_items.reserve(ktm::i18n::kLanguageCount);
        for (int i = 0; i < ktm::i18n::kLanguageCount; ++i) {
            language_items.emplace_back(ktm::i18n::language_name(static_cast<ktm::i18n::Language>(i)));
        }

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

        std::vector<ktui::WidgetPtr> cards;
        cards.push_back(make_combo_card(
            "Language", "Interface display language; follows the system by default",
            std::move(language_items), state.language_idx,
            [&state](int idx) {
                const int clamped = std::clamp(idx, 0, ktm::i18n::kLanguageCount - 1);
                state.language_idx.set(clamped);
                ktm::i18n::set_language(static_cast<ktm::i18n::Language>(clamped));
                if (state.app) {
                    state.app->dispatcher().post_task([&state]() {
                        if (state.rebuild_ui) state.rebuild_ui();
                    });
                } else if (state.rebuild_ui) {
                    state.rebuild_ui();
                }
            }));
        ktui::WidgetPtr backdrop_card;
        if (hw_active) {
            backdrop_card = make_combo_card(
                "Window backdrop", "Adjust Windows 11 native Mica and solid background effects",
                {ktui::ComboBoxItem(KTMT("Mica")), ktui::ComboBoxItem(KTMT("Mica Alt")), ktui::ComboBoxItem(KTMT("Acrylic")), ktui::ComboBoxItem(KTMT("Solid color"))},
                state.backdrop_idx,
                [&state](int idx) {
                    static constexpr ktui::WindowBackdrop kMap[] = {
                        ktui::WindowBackdrop::Mica, ktui::WindowBackdrop::MicaAlt,
                        ktui::WindowBackdrop::Acrylic, ktui::WindowBackdrop::None
                    };
                    if (state.window && idx >= 0 && idx < 4) state.window->set_backdrop(kMap[idx]);
                });
        } else {
            // CPU software rendering mode: omit Acrylic option (indices: 0=Mica, 1=MicaAlt, 2=Solid color -> backdrop_idx 3)
            const auto to_cpu_idx = [](int bd) -> int {
                if (bd == 1) return 1;
                if (bd == 3) return 2;
                return 0;
            };
            const auto from_cpu_idx = [](int idx) -> int {
                if (idx == 1) return 1;
                if (idx == 2) return 3;
                return 0;
            };
            backdrop_card = ktui::SettingsCard(KTMT("Window backdrop"))
                .description(KTMT("Adjust Windows 11 native Mica and solid background effects"))
                .child(
                    ktui::ComboBox({
                        ktui::ComboBoxItem(KTMT("Mica")),
                        ktui::ComboBoxItem(KTMT("Mica Alt")),
                        ktui::ComboBoxItem(KTMT("Solid color")),
                    })
                    .selected_index(to_cpu_idx(state.backdrop_idx.get()))
                    .width(kSettingsControlWidth)
                    .on_change([&state, from_cpu_idx](int idx, const std::string&) {
                        const int bd = from_cpu_idx(idx);
                        state.backdrop_idx.set(bd);
                        static constexpr ktui::WindowBackdrop kMap[] = {
                            ktui::WindowBackdrop::Mica, ktui::WindowBackdrop::MicaAlt,
                            ktui::WindowBackdrop::Acrylic, ktui::WindowBackdrop::None
                        };
                        if (state.window && bd >= 0 && bd < 4) state.window->set_backdrop(kMap[bd]);
                        save_ui_config(state);
                    })
                    .bind(state.backdrop_idx, [to_cpu_idx](ktui::RenderComboBox& cb, int bd) {
                        cb.set_selected_index(to_cpu_idx(bd));
                    })
                );
        }
        cards.push_back(
            ktui::SettingsExpander(KTMT("Theme & backdrop"))
                .description(KTMT("Customize application theme and Windows 11 backdrop material"))
                .expanded(true)
                .items({
                    ktui::SettingsCard(KTMT("App theme"))
                        .description(KTMT("Choose follow system, light, or dark Fluent 2 theme"))
                        .child(
                            ktui::SegmentedControl({
                                ktui::SegmentedItem(KTMT("Follow system")),
                                ktui::SegmentedItem(KTMT("Light")),
                                ktui::SegmentedItem(KTMT("Dark")),
                            })
                            .selected_index(std::clamp(state.theme_mode.get(), 0, 2))
                            .width(kSettingsControlWidth)
                            .on_change([&state](int idx) {
                                apply_theme_mode(state, idx);
                                save_ui_config(state);
                            })
                            .bind(state.theme_mode, [](ktui::RenderSegmentedControl& sc, int mode) {
                                sc.set_selected_index(std::clamp(mode, 0, 2));
                            })
                        ),
                    std::move(backdrop_card)
                })
        );
        {
            std::vector<ktui::WidgetPtr> color_cards;
            for (int i = 0; i < kPerfColorCount; ++i) {
                const size_t idx = static_cast<size_t>(i);
                const uint32_t cur = state.perf_colors[idx];
                const char* title_key = kPerfColorSlotTitleKeys[i];
                color_cards.push_back(
                    ktui::SettingsCard(KTMT(title_key))
                        .child(
                            ktui::HStack {
                                ktui::Box()
                                    .width(26.0f)
                                    .height(24.0f)
                                    .corner_radius(5.0f)
                                    .background_color(perf_rgb_to_ktcolor(cur))
                                    .border_color(ktui::Color{0.5f, 0.5f, 0.5f, 0.45f})
                                    .border_width(1.0f)
                                    .on_click([&state, i, title_key]() {
                                        show_perf_color_picker_dialog(state, i, title_key);
                                    }),
                                ktui::Button(format_hex_rgb_str(cur))
                                    .variant(ktui::ButtonVariant::Standard)
                                    .on_click([&state, i, title_key]() {
                                        show_perf_color_picker_dialog(state, i, title_key);
                                    })
                            }
                            .spacing(8.0f)
                            .align_items(ktui::AlignItems::Center)
                        )
                );
            }
            color_cards.push_back(
                ktui::SettingsCard(KTMT("Reset all curve colors"))
                    .description(KTMT("Restore default colors for all performance graphs"))
                    .child(
                        ktui::Button(KTMT("Reset all curve colors"))
                            .variant(ktui::ButtonVariant::Standard)
                            .on_click([&state]() {
                                state.perf_colors = kDefaultPerfColors;
                                set_perf_metric_colors(state.perf_colors);
                                clear_chart_inspect(state);
                                save_ui_config(state);
                                if (state.rebuild_ui) state.rebuild_ui();
                            })
                    )
            );
            cards.push_back(
                ktui::SettingsExpander(KTMT("Performance curve colors"))
                    .description(KTMT("Customize colors for CPU, memory, disk, network, GPU, and other performance graphs"))
                    .items(std::move(color_cards))
            );
        }
        cards.push_back(make_combo_card(
            "Interface & menu density", "Adjust table row height, layout spacing, and context menu size",
            {ktui::ComboBoxItem(KTMT("Compact")), ktui::ComboBoxItem(KTMT("Normal")), ktui::ComboBoxItem(KTMT("Comfortable"))},
            state.ui_density,
            [&state](int idx) {
                const int clamped = std::clamp(idx, 0, 2);
                state.ui_density.set(clamped);
                apply_ui_density(state, clamped);
                if (state.app) {
                    state.app->dispatcher().post_task([&state]() {
                        if (state.rebuild_ui) state.rebuild_ui();
                    });
                } else if (state.rebuild_ui) {
                    state.rebuild_ui();
                }
            }));
        cards.push_back(
            ktui::SettingsExpander(KTMT("Font"))
                .description(KTMT("Customize interface font family, size, and weight"))
                .items({
                    ktui::SettingsCard(KTMT("Interface font"))
                        .description(KTMT("Choose an installed system font; text without an explicit font uses it"))
                        .child(
                            ktui::ComboBox(std::move(font_family_items))
                                .selected_index(state.font_family_idx.get())
                                .width(kSettingsControlWidth)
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
                                .width(kSettingsControlWidth)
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
                                .width(kSettingsControlWidth)
                                .on_change([&state](int idx, const std::string&) {
                                    const int clamped = std::clamp(idx, 0, kFontWeightOptionCount - 1);
                                    state.font_weight_idx.set(clamped);
                                    apply_font_weight(state, clamped);
                                    save_ui_config(state);
                                })
                        )
                })
        );
        cards.push_back(
            ktui::SettingsExpander(KTMT("Performance & animations"))
                .description(KTMT("Configure DirectX 11 acceleration, interface animations, and pointer reveal"))
                .items({
                    ktui::SettingsCard(KTMT("Hardware acceleration (DirectX 11)"))
                        .description(hw_desc)
                        .child(
                            ktui::ToggleSwitch()
                                .checked(state.hardware_acceleration.get())
                                .on_change([&state](bool on) {
                                    save_ui_config(state);
                                    ktui::ContentDialog(KTMT("Restart required"))
                                        .content(on
                                            ? KTMT("DirectX 11 hardware acceleration has been enabled. Restart Task Manager now for it to take effect?")
                                            : KTMT("Hardware acceleration has been disabled (switched to CPU software rendering). Restart Task Manager now for it to take effect?"))
                                        .primary_button(KTMT("Restart now"))
                                        .close_button(KTMT("Restart later"))
                                        .on_result([&state](ktui::ContentDialogResult res) {
                                            if (res == ktui::ContentDialogResult::Primary) {
                                                relaunch_self(state);
                                            }
                                        })
                                        .show();
                                })
                                .bind_two_way(state.hardware_acceleration)
                        ),
                    ktui::SettingsCard(KTMT("Interface animations"))
                        .description(KTMT("Control global transitions and control animations; turning off animations lowers CPU usage on low-end devices and disables pointer reveal"))
                        .child(
                            ktui::ComboBox {
                                ktui::ComboBoxItem(KTMT("Follow system")),
                                ktui::ComboBoxItem(KTMT("On")),
                                ktui::ComboBoxItem(KTMT("Off"))
                            }
                            .selected_index(state.animation_mode.get())
                            .width(kSettingsControlWidth)
                            .on_change([&state](int idx, const std::string&) {
                                apply_motion_settings(idx, state.pointer_reveal_enabled.get());
                                if (!ktui::MotionSettings::animations_enabled() &&
                                    state.chart_scroll_phase.get() != 0.0f) {
                                    state.chart_scroll_phase.set(0.0f);
                                }
                                save_ui_config(state);
                            })
                            .bind_two_way(state.animation_mode)
                        ),
                    ktui::SettingsCard(KTMT("Pointer reveal effect"))
                        .description(KTMT("Hover highlight following the pointer on buttons, cards, and navigation items (can be toggled independently when animations are on; forced off when animations are off)"))
                        .child(
                            ktui::ToggleSwitch()
                                .checked(ktui::MotionSettings::effective_pointer_reveal_enabled())
                                .disabled(ktui::MotionSettings::is_pointer_reveal_forced_off())
                                .on_change([&state](bool on) {
                                    if (ktui::MotionSettings::is_pointer_reveal_forced_off()) {
                                        return;
                                    }
                                    state.pointer_reveal_enabled.set(on);
                                    ktui::Theme::set_global_pointer_reveal(on);
                                    save_ui_config(state);
                                })
                                .bind(state.animation_mode, [&state](ktui::RenderToggleSwitch& sw, int mode) {
                                    apply_motion_settings(mode, state.pointer_reveal_enabled.get());
                                    const bool forced_off = ktui::MotionSettings::is_pointer_reveal_forced_off();
                                    sw.set_disabled(forced_off);
                                    sw.set_checked(forced_off ? false : state.pointer_reveal_enabled.get(), false);
                                })
                        )
                })
        );
        return wrap_tab(std::move(cards));
    };

    auto build_general_tab = [&state, wrap_tab, make_combo_card, make_toggle_card, make_simple_toggle_card]() -> ktui::WidgetPtr {
        std::vector<ktui::WidgetPtr> cards;
        cards.push_back(make_combo_card(
            "Default start page", "Page opened by default when Task Manager starts",
            {
                ktui::ComboBoxItem(KTMT("Processes")), ktui::ComboBoxItem(KTMT("Performance")),
                ktui::ComboBoxItem(KTMT("App history")), ktui::ComboBoxItem(KTMT("Startup apps")),
                ktui::ComboBoxItem(KTMT("Users")), ktui::ComboBoxItem(KTMT("Details")),
                ktui::ComboBoxItem(KTMT("Services")), ktui::ComboBoxItem(KTMT("Connections")),
                ktui::ComboBoxItem(KTMT("File lock inspector"))
            },
            state.default_page_idx, nullptr));
        {
            static constexpr const char* kNavPageLabels[9] = {
                "Processes",
                "Performance",
                "App history",
                "Startup apps",
                "Users",
                "Details",
                "Services",
                "Connections",
                "File lock inspector"
            };
            static constexpr const char* kNavPageIds[9] = {
                "processes",
                "performance",
                "app_history",
                "startup",
                "users",
                "details",
                "services",
                "connections",
                "file_lock"
            };
            std::vector<ktui::WidgetPtr> nav_items;
            nav_items.reserve(9);
            for (int i = 0; i < 9; ++i) {
                const bool is_last_visible = state.nav_page_visible[i].get() && visible_nav_page_count(state) <= 1;
                nav_items.push_back(
                    ktui::SettingsCard(KTMT(kNavPageLabels[i]))
                        .child(
                            ktui::ToggleSwitch()
                                .checked(state.nav_page_visible[i].get())
                                .disabled(is_last_visible)
                                .on_change([&state, i](bool on) {
                                    if (!on && visible_nav_page_count(state) == 0) {
                                        state.nav_page_visible[i].set(true);
                                        return;
                                    }
                                    if (!on) {
                                        const int fallback_idx = first_visible_nav_page_idx(state);
                                        if (state.default_page_idx.get() == i) {
                                            state.default_page_idx.set(fallback_idx);
                                        }
                                        if (state.last_real_nav_id == kNavPageIds[i]) {
                                            state.last_real_nav_id = kNavPageIds[fallback_idx];
                                        }
                                    }
                                    state.nav_menu_rev.set(state.nav_menu_rev.get() + 1);
                                    save_ui_config(state);
                                })
                                .bind(state.nav_menu_rev, [&state, i](ktui::RenderToggleSwitch& sw, uint64_t) {
                                    const bool only_one = state.nav_page_visible[i].get() && visible_nav_page_count(state) <= 1;
                                    sw.set_disabled(only_one);
                                })
                                .bind_two_way(state.nav_page_visible[i])
                        )
                );
            }
            cards.push_back(
                ktui::SettingsExpander(KTMT("Sidebar navigation pages"))
                    .description(KTMT("Choose which pages appear in the left navigation menu (keep at least one)"))
                    .expanded(false)
                    .items(std::move(nav_items))
            );
        }
        cards.push_back(make_combo_card(
            "Real-time update speed", "Control the kernel sampling rate (press Space to pause/resume quickly)",
            {
                ktui::ComboBoxItem(KTMT("High (0.5 s)")), ktui::ComboBoxItem(KTMT("Normal (1.0 s)")),
                ktui::ComboBoxItem(KTMT("Low (2.0 s)")), ktui::ComboBoxItem(KTMT("Paused"))
            },
            state.update_speed_idx,
            [&state](int idx) { apply_update_speed(state, idx); }));
        cards.push_back(make_combo_card(
            "Byte unit system", "Switch the unit standard for memory, disk, network, and other capacity values",
            {
                ktui::ComboBoxItem(KTMT("Traditional (KB / MB / GB)")),
                ktui::ComboBoxItem(KTMT("Binary IEC (KiB / MiB / GiB)")),
                ktui::ComboBoxItem(KTMT("Decimal SI (kB / MB / GB)"))
            },
            state.byte_unit_idx,
            [&state](int idx) {
                set_byte_unit_mode(idx);
                state.rev.set(state.rev.get() + 1);
            }));
        cards.push_back(make_toggle_card(
            "Show virtual and bridged network adapters",
            "Include virtual interfaces such as Hyper-V vEthernet, VMware VMnet, and VPN adapters on the Performance page",
            state.show_virtual_network_adapters,
            [&state](bool) {
                state.rev.set(state.rev.get() + 1);
            }));
        cards.push_back(make_toggle_card(
            "Highlight unsigned or invalid binaries",
            "Show unsigned processes in yellow and binaries with invalid or forged signatures in red",
            state.highlight_unsigned_processes,
            [&state](bool) {
                state.rev.set(state.rev.get() + 1);
            }));
        cards.push_back(make_toggle_card(
            "Always on top", "Keep the Task Manager window above other windows",
            state.always_on_top,
            [&state](bool on) {
                if (state.window) {
                    state.window->set_always_on_top(on);
                    state.window->request_redraw();
                }
            }));
        cards.push_back(make_simple_toggle_card(
            "Minimize to tray on close", "Hide to the notification area when closing; exit fully from the tray menu",
            state.minimize_to_tray));
        cards.push_back(make_combo_card(
            "Tray icon display", "Choose the performance metric shown in the live tray bar icon (also switchable from the tray menu)",
            {
                ktui::ComboBoxItem(KTMT("CPU total usage")), ktui::ComboBoxItem(KTMT("Memory usage")),
                ktui::ComboBoxItem(KTMT("Disk active time")), ktui::ComboBoxItem(KTMT("Network throughput")),
                ktui::ComboBoxItem(KTMT("GPU total usage")), ktui::ComboBoxItem(KTMT("Static app icon"))
            },
            state.tray_metric_mode,
            [&state](int idx) {
                if (state.on_tray_metric_mode_changed) state.on_tray_metric_mode_changed(idx);
            }));
        return wrap_tab(std::move(cards));
    };

    auto build_system_tab = [&state, elevated, wrap_tab]() -> ktui::WidgetPtr {
        std::vector<ktui::WidgetPtr> cards;
        cards.push_back(
            ktui::SettingsCard(KTMT("Privilege status"))
                .description(elevated ? KTMT("Running as administrator (ETW process network monitoring and SeDebugPrivilege enabled)")
                                      : KTMT("Running as a standard user; elevating unlocks full process command lines, service control, and ETW network monitoring"))
                .child(
                    ktui::Box {
                        ktui::HStack {
                            ktui::Expanded {
                                ktui::Button(elevated ? KTMT("Elevated (Admin)") : KTMT("Restart as administrator"))
                                    .variant(elevated ? ktui::ButtonVariant::Subtle : ktui::ButtonVariant::Accent)
                                    .disabled(elevated)
                                    .on_click([&state]() {
                                        save_ui_config(state);
                                        relaunch_self_as_admin(state);
                                    })
                            }
                        }
                        .align_items(ktui::AlignItems::Center)
                    }
                    .width(kSettingsControlWidth)
                )
        );
        cards.push_back(
            ktui::SettingsCard(KTMT("Auto-elevate on startup"))
                .description(KTMT("If started as a standard user, automatically try to start as administrator"))
                .child(
                    ktui::ToggleSwitch()
                        .checked(state.auto_elevate_on_startup.get())
                        .on_change([&state](bool checked) {
                            save_ui_config(state);
#if defined(_WIN32)
                            if (checked && ktm::SystemController::is_elevated()) {
                                std::thread([]() {
                                    const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                                    (void)ktm::SystemController::sync_auto_elevate_scheduled_task(true);
                                    if (SUCCEEDED(hr)) ::CoUninitialize();
                                }).detach();
                            }
#else
                            (void)checked;
#endif
                        })
                        .bind_two_way(state.auto_elevate_on_startup)
                )
        );
        cards.push_back(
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
                )
        );
        cards.push_back(
            ktui::SettingsCard(KTMT("Explorer context menu: Inspect file locks with KTaskmgr"))
                .description(KTMT("Add 'Inspect file locks with KTaskmgr' to the Windows Explorer right-click menu for files and folders"))
                .child(
                    ktui::ToggleSwitch()
                        .checked(state.file_lock_context_menu.get())
                        .on_change([&state](bool enable) {
                            auto st = ktm::SystemController::set_file_lock_context_menu_enabled(enable);
                            if (!st.ok()) {
                                notify_status(KTMT("Explorer context menu: Inspect file locks with KTaskmgr"), st);
                                const bool actual = ktm::SystemController::is_file_lock_context_menu_enabled();
                                if (state.app) {
                                    state.app->dispatcher().post_task([&state, actual]() {
                                        state.file_lock_context_menu.set(actual);
                                    });
                                } else {
                                    state.file_lock_context_menu.set(actual);
                                }
                            }
                        })
                        .bind_two_way(state.file_lock_context_menu)
                )
        );
        const std::string mcp_json_preview = build_mcp_config_json();
        const std::string cli_cmd_preview = "\"" + current_exe_utf8() + "\" --summary --json";
        auto copy_mcp = [mcp_json_preview]() {
            copy_text_to_clipboard(mcp_json_preview);
            ktui::Toast(KTMT("Copied to clipboard"))
                .title(KTMT("MCP config"))
                .severity(ktui::ToastSeverity::Success)
                .show();
        };
        auto copy_cli = [cli_cmd_preview]() {
            copy_text_to_clipboard(cli_cmd_preview);
            ktui::Toast(KTMT("Copied to clipboard"))
                .title(KTMT("CLI command"))
                .severity(ktui::ToastSeverity::Success)
                .show();
        };
        cards.push_back(
            ktui::SettingsCard(KTMT("AI integration (MCP / CLI)"))
                .description(KTMT("Copy the non-HTTP stdio MCP config for AI clients, or invoke this executable directly with --help / --json"))
                .child(
                    ktui::SplitButton(KTMT("Copy MCP config"))
                        .accent(true)
                        .svg_path(menu_icons::kCopy)
                        .on_click(copy_mcp)
                        .items({
                            ktui::MenuFlyoutItem(KTMT("Copy MCP config"))
                                .svg_path(menu_icons::kCopy)
                                .on_click(copy_mcp),
                            ktui::MenuFlyoutItem(KTMT("Copy CLI command"))
                                .svg_path(menu_icons::kInspector)
                                .on_click(copy_cli)
                        })
                )
        );
        return wrap_tab(std::move(cards));
    };

    auto build_updates_tab = [&state, wrap_tab, make_combo_card, make_simple_toggle_card]() -> ktui::WidgetPtr {
        static constexpr float kControlWidth = kSettingsControlWidth;
        const std::string cur_ver = std::string("v") + ktm::Updater::current_version();
        const std::string card_header = std::string(KTMT("Software updates")) + " (" + cur_ver + ")";
        const std::string default_desc = KTMT("Click \"Check for updates\" to check the latest GitHub release");

        auto make_full_width_textbox = [&state](ktui::State<std::string>& bound_state,
                                                const char* placeholder) -> ktui::WidgetPtr {
            return ktui::Box {
                ktui::HStack {
                    ktui::Expanded {
                        ktui::TextBox(bound_state.get())
                            .placeholder(placeholder)
                            .on_change([&state](const std::string&) {
                                save_ui_config(state);
                            })
                            .bind_two_way(bound_state)
                    }
                }
                .align_items(ktui::AlignItems::Center)
            }
            .width(kControlWidth);
        };

        std::vector<ktui::WidgetPtr> cards;

        // 1. Version & Update Status Card (buttons aligned to kControlWidth, description updates live)
        cards.push_back(
            ktui::SettingsCard(card_header)
                .description(state.update_status_text.get().empty()
                                 ? default_desc
                                 : state.update_status_text.get())
                .bind(state.update_status_text, [card_header, default_desc](ktui::RenderSettingsCard& c, const std::string& s) {
                    c.set_properties(card_header,
                                     s.empty() ? default_desc : s,
                                     "", "", false, false, false, nullptr);
                })
                .child(
                    ktui::Box {
                        ktui::HStack {
                            ktui::Expanded {
                                ktui::Button(KTMT("Check for updates"))
                                    .variant(ktui::ButtonVariant::Standard)
                                    .on_click([&state]() {
                                        start_check_for_updates(state.shared_from_this(), true);
                                    })
                                    .bind(state.update_stage, [](ktui::RenderButton& b, int stage) {
                                        b.set_disabled(stage == 1 || stage == 4);
                                    })
                            },
                            ktui::Expanded {
                                ktui::Button(KTMT("Update now"))
                                    .variant(ktui::ButtonVariant::Accent)
                                    .on_click([&state]() {
                                        const int stg = state.update_stage.get();
                                        if (stg == 5 && !state.downloaded_update_path.empty()) {
                                            apply_downloaded_update(state);
                                        } else if (stg == 4) {
                                            cancel_update_operation(state);
                                        } else if (!state.latest_release.download_url.empty()) {
                                            start_download_update(state.shared_from_this(), false);
                                        }
                                    })
                                    .bind(state.update_stage, [](ktui::RenderButton& b, int stage) {
                                        if (stage == 5) {
                                            b.set_text(KTMT("Restart to update"));
                                            b.set_disabled(false);
                                        } else if (stage == 4) {
                                            b.set_text(KTMT("Cancel"));
                                            b.set_disabled(false);
                                        } else if (stage == 3) {
                                            b.set_text(KTMT("Download & update"));
                                            b.set_disabled(false);
                                        } else {
                                            b.set_text(KTMT("Update now"));
                                            b.set_disabled(true);
                                        }
                                    })
                            }
                        }
                        .align_items(ktui::AlignItems::Center)
                        .spacing(8.0f)
                    }
                    .width(kControlWidth)
                )
        );

        // Progress bar shown ONLY while checking or downloading (no duplicate status text)
        cards.push_back(
            ktui::Visibility {
                ktui::Box {
                    ktui::ProgressBar(state.update_progress.get())
                        .bind(state.update_progress, [](ktui::RenderProgressBar& pb, float v) {
                            pb.set_value(v);
                        })
                        .bind(state.update_stage, [&state](ktui::RenderProgressBar& pb, int stage) {
                            pb.set_indeterminate(stage == 1 || (stage == 4 && state.update_progress_indeterminate.get()));
                        })
                        .bind(state.update_progress_indeterminate, [&state](ktui::RenderProgressBar& pb, bool indet) {
                            const int stage = state.update_stage.get();
                            pb.set_indeterminate(stage == 1 || (stage == 4 && indet));
                        })
                }
                .padding(0.0f, 4.0f)
            }
            .visible(state.update_stage.get() == 1 || state.update_stage.get() == 4)
            .bind(state.update_stage, [](ktui::RenderVisibility& v, int stage) {
                v.set_visible(stage == 1 || stage == 4);
            })
        );

        // Release notes card shown whenever release info is available (including when already up to date)
        cards.push_back(
            ktui::Visibility {
                ktui::SettingsExpander(KTMT("Release notes"))
                    .description(state.latest_release.tag_name.empty()
                                     ? std::string(KTMT("What's new in the latest release"))
                                     : (state.latest_release.tag_name + " — " + KTMT("What's new in the latest release")))
                    .expanded(true)
                    .items({
                        ktui::Box {
                            ktui::Text(state.update_release_notes.get().empty()
                                           ? KTMT("No release notes provided")
                                           : state.update_release_notes.get())
                                .overflow(ktui::TextOverflow::Wrap)
                                .bind(state.update_release_notes, [](ktui::RenderText& txt, const std::string& notes) {
                                    txt.set_text(notes.empty() ? KTMT("No release notes provided") : notes);
                                })
                        }
                        .padding(12.0f, 10.0f)
                    })
            }
            .visible(state.update_stage.get() == 2 || state.update_stage.get() == 3 ||
                     state.update_stage.get() == 4 || state.update_stage.get() == 5)
            .bind(state.update_stage, [](ktui::RenderVisibility& v, int stage) {
                v.set_visible(stage == 2 || stage == 3 || stage == 4 || stage == 5);
            })
        );

        // 2. Auto check for updates
        cards.push_back(make_simple_toggle_card(
            "Automatically check for updates",
            "Check for new GitHub releases automatically on startup and periodically in the background",
            state.auto_check_updates));

        // 3. Update behavior (Auto update | Update notification)
        cards.push_back(make_combo_card(
            "Update behavior",
            "Choose whether to notify only, auto-download and prompt, or automatically restart to install updates",
            {
                ktui::ComboBoxItem(KTMT("Notify only (show banner & tray alert)")),
                ktui::ComboBoxItem(KTMT("Auto-download (prompt to restart)")),
                ktui::ComboBoxItem(KTMT("Auto-update (download & restart)"))
            },
            state.update_behavior, nullptr));

        // 4. GitHub acceleration mirror preset
        cards.push_back(make_combo_card(
            "GitHub acceleration mirror",
            "Speed up release checks and downloads in restricted network regions (automatically falls back to direct connection on failure; SHA-256 verified)",
            {
                ktui::ComboBoxItem(KTMT("Direct (GitHub official)")),
                ktui::ComboBoxItem("gh-proxy.org"),
                ktui::ComboBoxItem("ghfast.top"),
                ktui::ComboBoxItem(KTMT("Custom mirror URL"))
            },
            state.update_mirror_mode, nullptr));

        // 5. Custom mirror prefix URL
        cards.push_back(
            ktui::SettingsCard(KTMT("Custom mirror URL prefix"))
                .description(KTMT("Used when \"Custom mirror URL\" is selected, e.g. https://gh-proxy.org/"))
                .child(make_full_width_textbox(state.update_mirror_custom_url, "https://gh-proxy.org/"))
        );

        // 6. Custom HTTP proxy server
        cards.push_back(
            ktui::SettingsCard(KTMT("Custom HTTP proxy"))
                .description(KTMT("Optional proxy server for update requests (e.g. http://127.0.0.1:7890); leave empty to follow Windows system proxy"))
                .child(make_full_width_textbox(state.update_proxy_url, "http://127.0.0.1:7890"))
        );

        return wrap_tab(std::move(cards));
    };

    auto build_about_tab = [&state, elevated]() -> ktui::WidgetPtr {
        const bool hw_active = state.window && state.window->is_hardware_accelerated();
        const std::string render_mode_text = hw_active ? KTMT("DirectX 11 hardware acceleration") : KTMT("CPU software rendering (dirty-tile rasterization)");
        const std::string priv_text = elevated ? KTMT("Administrator") : KTMT("Standard user");

        auto make_info_row = [](const std::string& label, const std::string& value) -> ktui::WidgetPtr {
            return ktui::HStack {
                ktui::Box {
                    ktui::Text(label)
                        .font_size(13.0f)
                        .role(ktui::TextRole::Secondary)
                }
                .width(120.0f),
                ktui::Expanded {
                    ktui::TextBlock(value)
                        .font_size(13.0f)
                        .overflow(ktui::TextOverflow::Wrap)
                        .selectable(true)
                }
            }
            .align_items(ktui::AlignItems::FlexStart)
            .spacing(12.0f);
        };

        return ktui::ScrollView {
            ktui::Box {
                ktui::VStack {
                    // 头部标识与版本
                    ktui::VStack {
                        ktui::HStack {
                            ktui::Text("KTaskManager")
                                .font_size(26.0f)
                                .font_weight(ktui::FontWeight::SemiBold),
                            ktui::Text(std::string("v") + ktm::Updater::current_version())
                                .font_size(14.0f)
                                .role(ktui::TextRole::Secondary)
                        }
                        .align_items(ktui::AlignItems::Center)
                        .spacing(10.0f),
                        ktui::TextBlock(KTMT("A lightweight modern Task Manager built for Windows 11 — powered by MSVC C++20 and KerneTile / KTUI v2.3"))
                            .font_size(13.5f)
                            .role(ktui::TextRole::Secondary)
                            .overflow(ktui::TextOverflow::Wrap)
                    }
                    .align_items(ktui::AlignItems::Stretch)
                    .spacing(6.0f),

                    ktui::Divider(),

                    // 软件介绍
                    ktui::VStack {
                        ktui::Text(KTMT("About this app"))
                            .font_size(15.5f)
                            .font_weight(ktui::FontWeight::SemiBold),
                        ktui::TextBlock(KTMT("KTaskManager aims to recreate and enhance the Windows 11 Task Manager experience with minimal CPU and memory overhead. Built on a zero-exception / zero-RTTI C++20 core, it features process trees & app grouping, real-time CPU/Memory/Disk/Network/GPU graphs, ETW per-process network monitoring, TCP/UDP connection management, service & startup control, and a Restart Manager-based File Lock Inspector."))
                            .font_size(13.0f)
                            .role(ktui::TextRole::Secondary)
                            .overflow(ktui::TextOverflow::Wrap)
                            .selectable(true)
                    }
                    .align_items(ktui::AlignItems::Stretch)
                    .spacing(8.0f),

                    ktui::Divider(),

                    // 运行环境与技术信息
                    ktui::VStack {
                        ktui::Text(KTMT("Runtime & Tech Stack"))
                            .font_size(15.5f)
                            .font_weight(ktui::FontWeight::SemiBold),
                        make_info_row(KTMT("Render mode"), render_mode_text),
                        make_info_row(KTMT("Privilege level"), priv_text),
                        make_info_row(KTMT("Collection core"), KTMT("ktm_core (ETW / DXGI / PDH / NT Native API · Zero-exception & Zero-RTTI)")),
                        make_info_row(KTMT("UI & Renderer"), KTMT("KerneTile & KTUI v2.6 (DirectX 11 / CPU Dual-Tile Engine · Fluent 2 / Mica)"))
                    }
                    .align_items(ktui::AlignItems::Stretch)
                    .spacing(8.0f),

                    ktui::Divider(),

                    // 开源仓库与问题反馈
                    ktui::VStack {
                        ktui::Text(KTMT("Open Source & Feedback"))
                            .font_size(15.5f)
                            .font_weight(ktui::FontWeight::SemiBold),
                        ktui::TextBlock(KTMT("If you encounter bugs, rendering glitches, performance issues, or have feature suggestions, feel free to open an issue or join the discussion on GitHub."))
                            .font_size(13.0f)
                            .role(ktui::TextRole::Secondary)
                            .overflow(ktui::TextOverflow::Wrap),
                        ktui::HStack {
                            ktui::HyperlinkButton(KTMT("GitHub Repository (KTaskManager)"), "https://github.com/Laster-dev/KTaskManager")
                                .svg_path(menu_icons::kWindowSwitch)
                                .image_size(14.0f)
                                .font_size(13.0f),
                            ktui::HyperlinkButton(KTMT("Report Issues"), "https://github.com/Laster-dev/KTaskManager/issues")
                                .svg_path(menu_icons::kInfo)
                                .image_size(14.0f)
                                .font_size(13.0f),
                            ktui::HyperlinkButton(KTMT("UI Framework (KerneTile)"), "https://github.com/Laster-dev/KerneTile")
                                .svg_path(menu_icons::kInspector)
                                .image_size(14.0f)
                                .font_size(13.0f)
                        }
                        .align_items(ktui::AlignItems::Center)
                        .spacing(12.0f)
                    }
                    .align_items(ktui::AlignItems::Stretch)
                    .spacing(8.0f)
                }
                .align_items(ktui::AlignItems::Stretch)
                .spacing(16.0f)
            }
            .padding(18.0f, 24.0f)
        }.reserve_scrollbar_space(true).feather(true, 12.0f);
    };

    return ktui::Box {
        ktui::Pivot {
            ktui::PivotItem(KTMT("Appearance & Performance")),
            ktui::PivotItem(KTMT("General & Display")),
            ktui::PivotItem(KTMT("System & Privileges")),
            ktui::PivotItem(KTMT("Updates & Proxy")),
            ktui::PivotItem(KTMT("About"))
        }
        .selected_index(state.settings_pivot_idx.get())
        .font_size(14.5f)
        .item_spacing(6.0f)
        .show_divider(true)
        .bind_two_way(state.settings_pivot_idx)
        .content_builder([build_appearance_tab, build_general_tab, build_system_tab, build_updates_tab, build_about_tab](int idx) -> ktui::WidgetPtr {
            switch (idx) {
                case 0: return build_appearance_tab();
                case 1: return build_general_tab();
                case 2: return build_system_tab();
                case 3: return build_updates_tab();
                case 4: return build_about_tab();
                default: return build_appearance_tab();
            }
        })
    }
    .padding(8.0f, 12.0f, 0.0f, 12.0f);
}

} // namespace ktm::ui
