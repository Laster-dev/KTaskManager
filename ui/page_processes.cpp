#include "ui_state.hpp"

#include <algorithm>
#include <cstdio>
#include <unordered_map>

namespace ktm::ui {

namespace {

ktm::ProcessSortColumn map_proc_col(int col) noexcept {
    switch (col) {
        case 0: return ktm::ProcessSortColumn::Name;
        case 1: return ktm::ProcessSortColumn::Status;
        case 2: return ktm::ProcessSortColumn::Cpu;
        case 3: return ktm::ProcessSortColumn::Memory;
        case 4: return ktm::ProcessSortColumn::Disk;
        case 5: return ktm::ProcessSortColumn::Network;
        case 6: return ktm::ProcessSortColumn::Gpu;
        default: return ktm::ProcessSortColumn::Cpu;
    }
}

std::vector<ktui::DataGridRow> build_process_tree_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();

    std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
    pid_map.reserve(snap.processes.size());
    for (const auto& p : snap.processes) {
        pid_map.emplace(p.pid, &p);
    }

    const bool has_sort = (sort_col >= 0 && sort_dir != ktui::DataGridSortDirection::None);
    const auto sort_enum = has_sort ? map_proc_col(sort_col) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto groups = ktm::SnapshotQuery::query_process_groups(
        snap, sort_enum, {state.search_query.get(), descending}, true);

    std::vector<const ktm::ProcessGroup*> apps, bg, win_procs;
    for (const auto* g : groups) {
        if (g->category == ktm::ProcessCategory::App) apps.push_back(g);
        else if (g->category == ktm::ProcessCategory::Background) bg.push_back(g);
        else win_procs.push_back(g);
    }

    auto make_group_row = [&](const ktm::ProcessGroup* g, bool parent_expanded) -> ktui::DataGridRow {
        std::string title = g->name;
        if (g->child_pids.size() > 1) {
            title += " (" + std::to_string(g->child_pids.size()) + ")";
        }

        std::string status_str;
        if (g->any_not_responding) status_str = "无响应";
        else if (g->any_efficiency_mode) status_str = "效率模式";
        else if (g->any_suspended) status_str = "已挂起";

        double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                             ? (static_cast<double>(g->memory_bytes) * 100.0 /
                                static_cast<double>(snap.performance.memory.total_physical_bytes))
                             : 0.0;

        ktui::DataGridRow row({
            title,
            status_str,
            fmt_percent(g->cpu_percent),
            fmt_bytes(g->memory_bytes),
            fmt_rate_mb(g->disk_bytes_per_sec),
            fmt_net_mbps(g->network_bytes_per_sec * 8.0),
            fmt_percent(g->gpu_percent),
            power_usage_label(g->power_usage)
        });
        std::string grp_id = "grp:" + g->group_key;
        row.id(grp_id);
        row.icon_svg("M0 0"); // Reserve 20px slot for RealIconDataGridStyle RGBA bitmap icon
        (*state.proc_row_icons)[grp_id] = resolve_row_icon(state.engine.icon_cache(), g->primary_image_path);

        row.cell_meta({
            ktui::DataGridCellMeta{},
            efficiency_status_cell_meta(g->any_efficiency_mode),
            ktui::DataGridCellMeta{.heat = heat_from_percent(g->cpu_percent)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(g->disk_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(g->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(g->gpu_percent)},
            ktui::DataGridCellMeta{}
        });

        if (parent_expanded) {
            state.proc_row_pids.push_back(g->primary_pid);
        }

        if (g->child_pids.size() > 1) {
            const bool is_exp = state.expanded_groups.count(g->group_key) > 0;
            row.is_expanded(is_exp);
            std::vector<ktui::DataGridRow> children;
            children.reserve(g->child_pids.size());
            for (uint32_t cpid : g->child_pids) {
                auto it = pid_map.find(cpid);
                if (it == pid_map.end()) continue;
                const auto* cp = it->second;
                std::string cname = cp->display_name + " [" + std::to_string(cp->pid) + "]";
                std::string cstat = cp->is_efficiency_mode
                                        ? "效率模式"
                                        : (cp->status == ktm::ProcessStatus::Running ? "" : proc_status_label(cp->status));
                ktui::DataGridRow crow({
                    cname,
                    cstat,
                    fmt_percent(cp->cpu_percent),
                    fmt_bytes(cp->private_working_set_bytes),
                    fmt_rate_mb(cp->disk_total_bytes_per_sec),
                    fmt_net_mbps(cp->network_bytes_per_sec * 8.0),
                    fmt_percent(cp->gpu_percent),
                    power_usage_label(cp->power_usage)
                });
                std::string cid = "pid:" + std::to_string(cp->pid);
                crow.id(cid);
                crow.icon_svg("M0 0");
                // Pre-populate icon even while collapsed so expanding renders in 0ms!
                (*state.proc_row_icons)[cid] = resolve_row_icon(state.engine.icon_cache(), cp->image_path);
                crow.cell_meta({
                    ktui::DataGridCellMeta{},
                    efficiency_status_cell_meta(cp->is_efficiency_mode),
                    ktui::DataGridCellMeta{.heat = heat_from_percent(cp->cpu_percent)},
                    ktui::DataGridCellMeta{},
                    ktui::DataGridCellMeta{},
                    ktui::DataGridCellMeta{},
                    ktui::DataGridCellMeta{.heat = heat_from_percent(cp->gpu_percent)},
                    ktui::DataGridCellMeta{}
                });
                children.push_back(std::move(crow));
                if (parent_expanded && is_exp) {
                    state.proc_row_pids.push_back(cp->pid);
                }
            }
            row.children(std::move(children));
        }

        return row;
    };

    std::vector<ktui::DataGridRow> roots;

    auto add_category = [&](const char* cat_id, const std::string& label,
                            const std::vector<const ktm::ProcessGroup*>& list) {
        if (list.empty()) return;
        const bool cat_expanded = (state.collapsed_categories.count(cat_id) == 0);
        std::string hdr = label + " (" + std::to_string(list.size()) + ")";
        ktui::DataGridRow cat({hdr, "", "", "", "", "", "", ""});
        cat.id(cat_id);
        cat.is_group_header(true);
        cat.is_expanded(cat_expanded);
        state.proc_row_pids.push_back(0); // Header row has no PID

        std::vector<ktui::DataGridRow> children;
        children.reserve(list.size());
        for (const auto* g : list) {
            children.push_back(make_group_row(g, cat_expanded));
        }
        cat.children(std::move(children));
        roots.push_back(std::move(cat));
    };

    add_category("cat:apps", "应用", apps);
    add_category("cat:bg", "后台进程", bg);
    add_category("cat:win", "Windows 进程", win_procs);

    return roots;
}

std::vector<ktui::DataGridRow> build_process_hierarchy_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();

    const bool has_sort = (sort_col >= 0 && sort_dir != ktui::DataGridSortDirection::None);
    const auto sort_enum = has_sort ? map_proc_col(sort_col) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto filtered = ktm::SnapshotQuery::query_processes(
        snap, sort_enum, {state.search_query.get(), descending});

    std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
    pid_map.reserve(filtered.size());
    for (const auto* p : filtered) pid_map.emplace(p->pid, p);

    std::unordered_map<uint32_t, std::vector<const ktm::ProcessInfo*>> children_map;
    std::vector<const ktm::ProcessInfo*> roots_p;
    for (const auto* p : filtered) {
        if (p->parent_pid != 0 && p->parent_pid != p->pid && pid_map.count(p->parent_pid) > 0) {
            children_map[p->parent_pid].push_back(p);
        } else {
            roots_p.push_back(p);
        }
    }

    std::unordered_set<uint32_t> visited;
    auto build_node = [&](auto&& self, const ktm::ProcessInfo* p, bool parent_visible) -> ktui::DataGridRow {
        visited.insert(p->pid);
        std::string status_str = p->is_efficiency_mode
                                     ? "效率模式"
                                     : (p->status == ktm::ProcessStatus::Running ? "" : proc_status_label(p->status));
        double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                             ? (static_cast<double>(p->private_working_set_bytes) * 100.0 /
                                static_cast<double>(snap.performance.memory.total_physical_bytes))
                             : 0.0;

        std::string title = p->display_name + " [" + std::to_string(p->pid) + "]";
        ktui::DataGridRow row({
            title,
            status_str,
            fmt_percent(p->cpu_percent),
            fmt_bytes(p->private_working_set_bytes),
            fmt_rate_mb(p->disk_total_bytes_per_sec),
            fmt_net_mbps(p->network_bytes_per_sec * 8.0),
            fmt_percent(p->gpu_percent),
            power_usage_label(p->power_usage)
        });
        std::string tid = "tree:" + std::to_string(p->pid);
        row.id(tid);
        row.icon_svg("M0 0");
        (*state.proc_row_icons)[tid] = resolve_row_icon(state.engine.icon_cache(), p->image_path);
        row.cell_meta({
            ktui::DataGridCellMeta{},
            efficiency_status_cell_meta(p->is_efficiency_mode),
            ktui::DataGridCellMeta{.heat = heat_from_percent(p->cpu_percent)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(p->disk_total_bytes_per_sec / (1024.0 * 1024.0) * 4.0)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(p->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)},
            ktui::DataGridCellMeta{.heat = heat_from_percent(p->gpu_percent)},
            ktui::DataGridCellMeta{}
        });

        if (parent_visible) {
            state.proc_row_pids.push_back(p->pid);
        }

        auto cit = children_map.find(p->pid);
        if (cit != children_map.end() && !cit->second.empty()) {
            const bool is_exp = (state.collapsed_tree_pids.count(p->pid) == 0);
            row.is_expanded(is_exp);
            std::vector<ktui::DataGridRow> kids;
            kids.reserve(cit->second.size());
            for (const auto* cp : cit->second) {
                if (visited.count(cp->pid) == 0) {
                    kids.push_back(self(self, cp, parent_visible && is_exp));
                }
            }
            if (!kids.empty()) row.children(std::move(kids));
        }
        return row;
    };

    std::vector<ktui::DataGridRow> out;
    out.reserve(roots_p.size());
    for (const auto* rp : roots_p) {
        if (visited.count(rp->pid) == 0) {
            out.push_back(build_node(build_node, rp, true));
        }
    }
    return out;
}

void update_processes_grid(UiAppState& state, ktui::RenderDataGrid& grid) {
    if (!state.snapshot) return;
    const auto& snap = *state.snapshot;
    const auto& perf = snap.performance;

    double max_disk = 0.0;
    for (const auto& d : perf.disks) {
        if (d.active_time_percent > max_disk) max_disk = d.active_time_percent;
    }
    double max_gpu = 0.0;
    for (const auto& g : perf.gpus) {
        if (g.overall_utilization > max_gpu) max_gpu = g.overall_utilization;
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
    grid.update_column_summary(6, fmt_percent(max_gpu, 0));

    // Preserve user's active column sort and category/group/tree expand states across ticks!
    if (state.proc_view_mode.get() == 1) {
        grid.set_tree_rows(build_process_hierarchy_rows(state, snap, grid.sorted_column(), grid.sort_direction()));
    } else {
        grid.set_tree_rows(build_process_tree_rows(state, snap, grid.sorted_column(), grid.sort_direction()));
    }
}

} // namespace

ktui::WidgetPtr build_processes_page(UiAppState& state) {
    auto grid = ktui::DataGrid()
        .columns({
            ktui::DataGridColumn("名称").width(270.0f).sortable(true),
            ktui::DataGridColumn("状态").width(106.0f).sortable(true),
            ktui::DataGridColumn("CPU").summary("0%").width(86.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("内存").summary("0%").width(102.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("磁盘").summary("0%").width(96.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("网络").summary("0%").width(96.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("GPU").summary("0%").width(82.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("电源使用情况").width(100.0f).sortable(true)
        })
        .row_height(30.0f)
        .tabular_nums(true)
        .style(RealIconDataGridStyle(state.proc_row_icons))
        .on_row_selected([&state](size_t idx) {
            if (idx < state.proc_row_pids.size()) {
                state.selected_proc_pid.set(state.proc_row_pids[idx]);
            }
        })
        .on_row_expanded([&state](const std::string& row_id, bool expanded) {
            if (row_id.rfind("cat:", 0) == 0) {
                if (expanded) state.collapsed_categories.erase(row_id);
                else state.collapsed_categories.insert(row_id);
            } else if (row_id.rfind("grp:", 0) == 0) {
                std::string gkey = row_id.substr(4);
                if (expanded) state.expanded_groups.insert(gkey);
                else state.expanded_groups.erase(gkey);
            } else if (row_id.rfind("tree:", 0) == 0) {
                uint32_t tpid = static_cast<uint32_t>(std::strtoul(row_id.c_str() + 5, nullptr, 10));
                if (expanded) state.collapsed_tree_pids.erase(tpid);
                else state.collapsed_tree_pids.insert(tpid);
            }
        })
        .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            uint32_t pid = state.selected_proc_pid.get();
            if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.proc_row_pids.size()) {
                pid = state.proc_row_pids[static_cast<size_t>(ev.vis_row)];
                state.selected_proc_pid.set(pid);
            }
            if (pid == 0 || !state.snapshot) {
                return {};
            }
            const auto* proc = ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid);
            std::string pname = proc ? proc->name : ("PID " + std::to_string(pid));
            std::string ppath = proc ? proc->image_path : "";
            bool is_eff = proc ? proc->is_efficiency_mode : false;
            uint64_t hwnd = (proc && !proc->windows.empty()) ? proc->windows.front().hwnd : 0;

            std::vector<ktui::MenuFlyoutItem> items;
            if (hwnd != 0) {
                items.push_back(ktui::MenuFlyoutItem("切换至").on_click([hwnd]() {
                    notify_status("切换至窗口", ktm::ProcessController::switch_to_window(hwnd));
                }));
                items.push_back(ktui::MenuFlyoutItem("置于顶层").on_click([hwnd]() {
                    notify_status("置于顶层", ktm::ProcessController::bring_to_front(hwnd));
                }));
                items.push_back(ktui::MenuFlyoutItem("窗口操作").sub_items({
                    ktui::MenuFlyoutItem("最小化").on_click([hwnd]() {
                        notify_status("最小化窗口", ktm::ProcessController::minimize_window(hwnd));
                    }),
                    ktui::MenuFlyoutItem("最大化").on_click([hwnd]() {
                        notify_status("最大化窗口", ktm::ProcessController::maximize_window(hwnd));
                    }),
                    ktui::MenuFlyoutItem("关闭窗口").on_click([hwnd]() {
                        notify_status("关闭窗口", ktm::ProcessController::close_window(hwnd));
                    })
                }));
                items.push_back(ktui::MenuFlyoutItem::separator());
            }

            items.push_back(ktui::MenuFlyoutItem("结束任务")
                .shortcut("Del")
                .on_click([pid]() {
                    notify_status("结束任务", ktm::ProcessController::terminate_process(pid));
                }));
            items.push_back(ktui::MenuFlyoutItem("结束进程树")
                .on_click([pid]() {
                    notify_status("结束进程树", ktm::ProcessController::terminate_process_tree(pid));
                }));
            items.push_back(ktui::MenuFlyoutItem("重新启动")
                .on_click([pid]() {
                    auto r = ktm::ProcessController::restart_process(pid);
                    notify_status("重新启动进程", r.status);
                }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem("效率模式")
                .is_checkable(true)
                .checked(is_eff)
                .on_click([pid, is_eff]() {
                    notify_status("效率模式", ktm::ProcessController::set_efficiency_mode(pid, !is_eff));
                }));
            items.push_back(ktui::MenuFlyoutItem("创建内存转储文件")
                .on_click([pid, pname]() { show_create_dump_flow(pid, pname); }));
            items.push_back(ktui::MenuFlyoutItem("进程检查器 (深度详情)")
                .on_click([&state, pid]() { show_process_inspector_dialog(state, pid); }));
            items.push_back(ktui::MenuFlyoutItem("转到详细信息")
                .on_click([&state, pid]() {
                    state.selected_detail_pid.set(pid);
                    state.pending_select_detail_pid = pid;
                    state.nav_selected.set("details");
                }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            const int vm = state.proc_view_mode.get();
            items.push_back(ktui::MenuFlyoutItem("视图模式").sub_items({
                ktui::MenuFlyoutItem("应用分组").radio(true).checked(vm == 0).on_click([&state]() { state.proc_view_mode.set(0); }),
                ktui::MenuFlyoutItem("进程树 (父子层级)").radio(true).checked(vm == 1).on_click([&state]() { state.proc_view_mode.set(1); })
            }));
            items.push_back(ktui::MenuFlyoutItem("文件锁检查器...")
                .on_click([&state]() { show_file_lock_inspector_flow(state); }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem("打开文件所在的位置")
                .disabled(ppath.empty())
                .on_click([ppath]() {
                    notify_status("打开文件所在的位置", ktm::ProcessController::open_file_location(ppath));
                }));
            items.push_back(ktui::MenuFlyoutItem("联机搜索")
                .on_click([pname]() {
                    ktm::SystemController::search_online(pname);
                }));
            items.push_back(ktui::MenuFlyoutItem("属性")
                .disabled(ppath.empty())
                .on_click([ppath]() {
                    notify_status("属性", ktm::ProcessController::show_file_properties(ppath));
                }));
            return items;
        })
        .bind(state.rev, [&state](ktui::RenderDataGrid& n, uint64_t) {
            update_processes_grid(state, n);
        })
        .bind(state.proc_view_mode, [&state](ktui::RenderDataGrid& n, int) {
            update_processes_grid(state, n);
        })
        .bind(state.search_query, [&state](ktui::RenderDataGrid& n, const std::string&) {
            update_processes_grid(state, n);
        });

    return std::move(grid);
}

} // namespace ktm::ui
