#include "ui_state.hpp"
#include "context_menu_kit.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <unordered_map>

namespace ktm::ui {

namespace {

enum class ProcColId : uint8_t {
    Name = 0,
    Pid,
    Type,
    Status,
    Publisher,
    ImageName,
    CommandLine,
    Cpu,
    Memory,
    Disk,
    Network,
    Gpu,
    PowerUsage
};

struct ProcColMeta {
    ProcColId id;
    const char* title;
    float width;
    bool numeric;
    bool has_summary;
    bool default_on;
};

constexpr ProcColMeta kProcCols[] = {
    {ProcColId::Name,        "Name",         250.0f, false, false, true},
    {ProcColId::Pid,         "PID",           74.0f, true,  false, false},
    {ProcColId::Type,        "Type",          92.0f, false, false, false},
    {ProcColId::Status,      "Status",         100.0f, false, false, true},
    {ProcColId::Publisher,   "Publisher",       156.0f, false, false, false},
    {ProcColId::ImageName,   "Process name",     146.0f, false, false, false},
    {ProcColId::CommandLine, "Command line",       240.0f, false, false, false},
    {ProcColId::Cpu,         "CPU",           84.0f, true,  true,  true},
    {ProcColId::Memory,      "Memory",         100.0f, true,  true,  true},
    {ProcColId::Disk,        "Disk",          94.0f, true,  true,  true},
    {ProcColId::Network,     "Network",          94.0f, true,  true,  true},
    {ProcColId::Gpu,         "GPU",           80.0f, true,  true,  true},
    {ProcColId::PowerUsage,  "Power usage", 100.0f, false, false, true},
};

constexpr size_t kProcColCount = sizeof(kProcCols) / sizeof(kProcCols[0]);

std::string lower_copy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

const char* category_label(ktm::ProcessCategory cat) noexcept {
    switch (cat) {
        case ktm::ProcessCategory::App:        return KTMT("Apps");
        case ktm::ProcessCategory::Background: return KTMT("Background processes");
        case ktm::ProcessCategory::Windows:    return KTMT("Windows processes");
        default:                               return "-";
    }
}

void ensure_proc_cols_init(UiAppState& state) {
    if (state.proc_visible_cols.size() != kProcColCount) {
        state.proc_visible_cols.resize(kProcColCount);
        for (size_t i = 0; i < kProcColCount; ++i) {
            state.proc_visible_cols[i] = kProcCols[i].default_on;
        }
    }
    state.proc_visible_cols[0] = true; // Name always visible
    if (state.proc_col_widths.size() != kProcColCount) {
        state.proc_col_widths.resize(kProcColCount);
        for (size_t i = 0; i < kProcColCount; ++i) {
            state.proc_col_widths[i] = kProcCols[i].width;
        }
    }
}

std::vector<size_t> active_proc_col_indices(const UiAppState& state) {
    std::vector<size_t> out;
    out.push_back(0);
    for (size_t i = 1; i < kProcColCount && i < state.proc_visible_cols.size(); ++i) {
        if (state.proc_visible_cols[i]) out.push_back(i);
    }
    return out;
}

std::vector<ktui::DataGridColumn> build_proc_grid_columns(const UiAppState& state) {
    std::vector<ktui::DataGridColumn> cols;
    const auto active = active_proc_col_indices(state);
    cols.reserve(active.size());
    for (size_t idx : active) {
        const auto& m = kProcCols[idx];
        float w = (idx < state.proc_col_widths.size() && state.proc_col_widths[idx] >= 36.0f)
                      ? state.proc_col_widths[idx]
                      : m.width;
        ktui::DataGridColumn c(KTMT(m.title));
        c.width(w).sortable(true).numeric(m.numeric);
        if (m.has_summary) {
            c.summary("0%");
        }
        cols.push_back(std::move(c));
    }
    return cols;
}

ktm::ProcessSortColumn map_proc_col_id(ProcColId cid) noexcept {
    switch (cid) {
        case ProcColId::Name:        return ktm::ProcessSortColumn::Name;
        case ProcColId::Pid:         return ktm::ProcessSortColumn::Pid;
        case ProcColId::Status:      return ktm::ProcessSortColumn::Status;
        case ProcColId::Cpu:         return ktm::ProcessSortColumn::Cpu;
        case ProcColId::Memory:      return ktm::ProcessSortColumn::Memory;
        case ProcColId::Disk:        return ktm::ProcessSortColumn::Disk;
        case ProcColId::Network:     return ktm::ProcessSortColumn::Network;
        case ProcColId::Gpu:         return ktm::ProcessSortColumn::Gpu;
        default:                     return ktm::ProcessSortColumn::Name;
    }
}

bool needs_custom_group_sort(ProcColId cid) noexcept {
    return cid == ProcColId::Type || cid == ProcColId::Publisher ||
           cid == ProcColId::ImageName || cid == ProcColId::CommandLine ||
           cid == ProcColId::PowerUsage;
}

int cmp_proc_info_extra(const ktm::ProcessInfo* a, const ktm::ProcessInfo* b, ProcColId cid) {
    auto cmp_str = [](const std::string& x, const std::string& y) {
        auto lx = lower_copy(x), ly = lower_copy(y);
        return (lx < ly) ? -1 : ((lx > ly) ? 1 : 0);
    };
    switch (cid) {
        case ProcColId::Type:
            return (a->category < b->category) ? -1 : ((a->category > b->category) ? 1 : 0);
        case ProcColId::Publisher:   return cmp_str(a->publisher, b->publisher);
        case ProcColId::ImageName:   return cmp_str(a->name, b->name);
        case ProcColId::CommandLine: return cmp_str(a->command_line, b->command_line);
        case ProcColId::PowerUsage:
            return (a->power_usage < b->power_usage) ? -1 : ((a->power_usage > b->power_usage) ? 1 : 0);
        default: return 0;
    }
}

void build_group_cells(
    const ktm::ProcessGroup* g,
    const ktm::ProcessInfo* primary,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    std::vector<std::string>& out_cells,
    std::vector<ktui::DataGridCellMeta>& out_meta) {
    std::string title = g->name;
    if (g->child_pids.size() > 1) {
        title += " (" + std::to_string(g->child_pids.size()) + ")";
    }
    std::string status_str;
    if (g->any_not_responding) status_str = KTMT("Not responding");
    else if (g->any_efficiency_mode) status_str = KTMT("Efficiency mode");
    else if (g->any_suspended) status_str = KTMT("Suspended");

    const double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                               ? (static_cast<double>(g->memory_bytes) * 100.0 /
                                  static_cast<double>(snap.performance.memory.total_physical_bytes))
                               : 0.0;

    out_cells.reserve(active_cols.size());
    out_meta.reserve(active_cols.size());
    for (size_t idx : active_cols) {
        switch (kProcCols[idx].id) {
            case ProcColId::Name:
                out_cells.push_back(title);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Pid:
                out_cells.push_back(g->primary_pid > 0 ? std::to_string(g->primary_pid) : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Type:
                out_cells.push_back(category_label(g->category));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Status:
                out_cells.push_back(status_str);
                out_meta.push_back(efficiency_status_cell_meta(g->any_efficiency_mode));
                break;
            case ProcColId::Publisher:
                out_cells.push_back(primary ? primary->publisher : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::ImageName:
                out_cells.push_back(primary ? primary->name : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::CommandLine:
                out_cells.push_back(primary ? primary->command_line : "");
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Cpu:
                out_cells.push_back(fmt_percent(g->cpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->cpu_percent)});
                break;
            case ProcColId::Memory:
                out_cells.push_back(fmt_bytes(g->memory_bytes));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)});
                break;
            case ProcColId::Disk:
                out_cells.push_back(fmt_rate_mb(g->disk_bytes_per_sec));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->disk_bytes_per_sec / (1024.0 * 1024.0) * 4.0)});
                break;
            case ProcColId::Network:
                out_cells.push_back(fmt_net_mbps(g->network_bytes_per_sec * 8.0));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)});
                break;
            case ProcColId::Gpu:
                out_cells.push_back(fmt_percent(g->gpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(g->gpu_percent)});
                break;
            case ProcColId::PowerUsage:
                out_cells.push_back(power_usage_label(g->power_usage));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
        }
    }
}

void build_process_cells(
    const ktm::ProcessInfo* p,
    const std::string& display_title,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    bool detailed_heat,
    std::vector<std::string>& out_cells,
    std::vector<ktui::DataGridCellMeta>& out_meta) {
    std::string cstat = p->is_efficiency_mode
                            ? KTMT("Efficiency mode")
                            : (p->status == ktm::ProcessStatus::Running ? "" : proc_status_label(p->status));
    const double mem_pct = (snap.performance.memory.total_physical_bytes > 0)
                               ? (static_cast<double>(p->private_working_set_bytes) * 100.0 /
                                  static_cast<double>(snap.performance.memory.total_physical_bytes))
                               : 0.0;

    out_cells.reserve(active_cols.size());
    out_meta.reserve(active_cols.size());
    for (size_t idx : active_cols) {
        switch (kProcCols[idx].id) {
            case ProcColId::Name:
                out_cells.push_back(display_title);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Pid:
                out_cells.push_back(std::to_string(p->pid));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Type:
                out_cells.push_back(category_label(p->category));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Status:
                out_cells.push_back(cstat);
                out_meta.push_back(efficiency_status_cell_meta(p->is_efficiency_mode));
                break;
            case ProcColId::Publisher:
                out_cells.push_back(p->publisher);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::ImageName:
                out_cells.push_back(p->name);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::CommandLine:
                out_cells.push_back(p->command_line);
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
            case ProcColId::Cpu:
                out_cells.push_back(fmt_percent(p->cpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(p->cpu_percent)});
                break;
            case ProcColId::Memory:
                out_cells.push_back(fmt_bytes(p->private_working_set_bytes));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(mem_pct * 2.5)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Disk:
                out_cells.push_back(fmt_rate_mb(p->disk_total_bytes_per_sec));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(p->disk_total_bytes_per_sec / (1024.0 * 1024.0) * 4.0)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Network:
                out_cells.push_back(fmt_net_mbps(p->network_bytes_per_sec * 8.0));
                out_meta.push_back(detailed_heat ? ktui::DataGridCellMeta{.heat = heat_from_percent(p->network_bytes_per_sec * 8.0 / 1'000'000.0 * 4.0)} : ktui::DataGridCellMeta{});
                break;
            case ProcColId::Gpu:
                out_cells.push_back(fmt_percent(p->gpu_percent));
                out_meta.push_back(ktui::DataGridCellMeta{.heat = heat_from_percent(p->gpu_percent)});
                break;
            case ProcColId::PowerUsage:
                out_cells.push_back(power_usage_label(p->power_usage));
                out_meta.push_back(ktui::DataGridCellMeta{});
                break;
        }
    }
}

std::vector<ktui::DataGridRow> build_process_tree_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();

    std::unordered_map<uint32_t, const ktm::ProcessInfo*> pid_map;
    pid_map.reserve(snap.processes.size());
    for (const auto& p : snap.processes) {
        pid_map.emplace(p.pid, &p);
    }

    const bool has_sort = (sort_col >= 0 && static_cast<size_t>(sort_col) < active_cols.size() &&
                           sort_dir != ktui::DataGridSortDirection::None);
    const ProcColId sort_id = has_sort ? kProcCols[active_cols[static_cast<size_t>(sort_col)]].id : ProcColId::Name;
    const auto sort_enum = has_sort ? map_proc_col_id(sort_id) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto groups = ktm::SnapshotQuery::query_process_groups(
        snap, sort_enum, {state.search_query.get(), descending}, true);

    if (has_sort && needs_custom_group_sort(sort_id)) {
        std::stable_sort(groups.begin(), groups.end(), [&](const ktm::ProcessGroup* a, const ktm::ProcessGroup* b) {
            int ord = 0;
            if (sort_id == ProcColId::Type) {
                ord = (a->category < b->category) ? -1 : ((a->category > b->category) ? 1 : 0);
            } else if (sort_id == ProcColId::PowerUsage) {
                ord = (a->power_usage < b->power_usage) ? -1 : ((a->power_usage > b->power_usage) ? 1 : 0);
            } else {
                auto ia = pid_map.find(a->primary_pid);
                auto ib = pid_map.find(b->primary_pid);
                if (ia != pid_map.end() && ib != pid_map.end()) {
                    ord = cmp_proc_info_extra(ia->second, ib->second, sort_id);
                }
            }
            if (ord == 0) return lower_copy(a->name) < lower_copy(b->name);
            return descending ? (ord > 0) : (ord < 0);
        });
    }

    std::vector<const ktm::ProcessGroup*> apps, bg, win_procs;
    for (const auto* g : groups) {
        if (g->category == ktm::ProcessCategory::App) apps.push_back(g);
        else if (g->category == ktm::ProcessCategory::Background) bg.push_back(g);
        else win_procs.push_back(g);
    }

    auto make_group_row = [&](const ktm::ProcessGroup* g, bool parent_expanded) -> ktui::DataGridRow {
        const ktm::ProcessInfo* primary = nullptr;
        if (auto pit = pid_map.find(g->primary_pid); pit != pid_map.end()) {
            primary = pit->second;
        }
        std::vector<std::string> cells;
        std::vector<ktui::DataGridCellMeta> metas;
        build_group_cells(g, primary, snap, active_cols, cells, metas);

        ktui::DataGridRow row(std::move(cells));
        std::string grp_id = "grp:" + g->group_key;
        row.id(grp_id);
        row.icon_svg("M0 0");
        (*state.proc_row_icons)[grp_id] = resolve_row_icon(state.engine.icon_cache(), g->primary_image_path);
        row.cell_meta(std::move(metas));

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
                std::vector<std::string> ccells;
                std::vector<ktui::DataGridCellMeta> cmetas;
                build_process_cells(cp, cname, snap, active_cols, false, ccells, cmetas);

                ktui::DataGridRow crow(std::move(ccells));
                std::string cid = "pid:" + std::to_string(cp->pid);
                crow.id(cid);
                crow.icon_svg("M0 0");
                (*state.proc_row_icons)[cid] = resolve_row_icon(state.engine.icon_cache(), cp->image_path);
                crow.cell_meta(std::move(cmetas));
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
        std::vector<std::string> hdr_cells(active_cols.size(), "");
        hdr_cells[0] = label + " (" + std::to_string(list.size()) + ")";
        ktui::DataGridRow cat(std::move(hdr_cells));
        cat.id(cat_id);
        cat.is_group_header(true);
        cat.is_expanded(cat_expanded);
        state.proc_row_pids.push_back(0);

        std::vector<ktui::DataGridRow> children;
        children.reserve(list.size());
        for (const auto* g : list) {
            children.push_back(make_group_row(g, cat_expanded));
        }
        cat.children(std::move(children));
        roots.push_back(std::move(cat));
    };

    add_category("cat:apps", KTMT("Apps"), apps);
    add_category("cat:bg", KTMT("Background processes"), bg);
    add_category("cat:win", KTMT("Windows processes"), win_procs);

    return roots;
}

std::vector<ktui::DataGridRow> build_process_hierarchy_rows(
    UiAppState& state,
    const ktm::SystemSnapshot& snap,
    const std::vector<size_t>& active_cols,
    int sort_col,
    ktui::DataGridSortDirection sort_dir) {
    state.proc_row_pids.clear();
    state.proc_row_icons->clear();

    const bool has_sort = (sort_col >= 0 && static_cast<size_t>(sort_col) < active_cols.size() &&
                           sort_dir != ktui::DataGridSortDirection::None);
    const ProcColId sort_id = has_sort ? kProcCols[active_cols[static_cast<size_t>(sort_col)]].id : ProcColId::Name;
    const auto sort_enum = has_sort ? map_proc_col_id(sort_id) : ktm::ProcessSortColumn::Name;
    const bool descending = has_sort ? (sort_dir == ktui::DataGridSortDirection::Descending) : false;

    auto filtered = ktm::SnapshotQuery::query_processes(
        snap, sort_enum, {state.search_query.get(), descending});

    if (has_sort && needs_custom_group_sort(sort_id)) {
        std::stable_sort(filtered.begin(), filtered.end(), [&](const ktm::ProcessInfo* a, const ktm::ProcessInfo* b) {
            int ord = cmp_proc_info_extra(a, b, sort_id);
            if (ord == 0) return lower_copy(a->display_name) < lower_copy(b->display_name);
            return descending ? (ord > 0) : (ord < 0);
        });
    }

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
        std::string title = p->display_name + " [" + std::to_string(p->pid) + "]";
        std::vector<std::string> cells;
        std::vector<ktui::DataGridCellMeta> metas;
        build_process_cells(p, title, snap, active_cols, true, cells, metas);

        ktui::DataGridRow row(std::move(cells));
        std::string tid = "tree:" + std::to_string(p->pid);
        row.id(tid);
        row.icon_svg("M0 0");
        (*state.proc_row_icons)[tid] = resolve_row_icon(state.engine.icon_cache(), p->image_path);
        row.cell_meta(std::move(metas));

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

void show_select_proc_columns_dialog(UiAppState& state) {
    if (!state.window) return;
    ensure_proc_cols_init(state);

    auto draft = std::make_shared<std::vector<bool>>(state.proc_visible_cols);
    std::vector<ktui::WidgetPtr> checks;
    checks.reserve(kProcColCount - 1);
    for (size_t i = 1; i < kProcColCount; ++i) {
        checks.push_back(
            ktui::Checkbox(KTMT(kProcCols[i].title))
                .checked((*draft)[i])
                .on_change([draft, i](bool on) {
                    (*draft)[i] = on;
                })
        );
    }

    ktui::WidgetPtr body = ktui::ScrollView {
        ktui::VStack(std::move(checks))
            .align_items(ktui::AlignItems::Stretch)
            .spacing(8.0f)
    }.max_height(320.0f).reserve_scrollbar_space(true);

    ktui::ContentDialog(KTMT("Select columns (Processes)"))
        .content(KTMT("Choose the columns to show on the Processes page."))
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .secondary_button(KTMT("Restore defaults"))
        .close_button(KTMT("Cancel"))
        .width(360.0f)
        .on_result([&state, draft](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Primary) {
                state.proc_visible_cols = *draft;
                state.proc_visible_cols[0] = true;
                ++state.proc_cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            } else if (res == ktui::ContentDialogResult::Secondary) {
                state.proc_visible_cols.clear();
                ensure_proc_cols_init(state);
                ++state.proc_cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            }
        })
        .show();
}

void sync_proc_layout_from_grid(UiAppState& state, ktui::RenderDataGrid& grid, const std::vector<size_t>& active_cols) {
    const auto& widths = grid.column_widths();
    if (widths.size() == active_cols.size()) {
        for (size_t i = 0; i < active_cols.size(); ++i) {
            state.proc_col_widths[active_cols[i]] = widths[i];
        }
    }
    state.proc_sort_col = grid.sorted_column();
    state.proc_sort_dir = static_cast<int>(grid.sort_direction());
}

void update_processes_grid(UiAppState& state, ktui::RenderDataGrid& grid, bool allow_freeze) {
    if (!state.snapshot) return;
    ensure_proc_cols_init(state);

    const bool cols_changed = (state.proc_applied_cols_rev != state.proc_cols_rev);
    auto active_cols = active_proc_col_indices(state);
    if (!cols_changed) {
        sync_proc_layout_from_grid(state, grid, active_cols);
    } else {
        grid.set_columns(build_proc_grid_columns(state));
        state.proc_applied_cols_rev = state.proc_cols_rev;
        active_cols = active_proc_col_indices(state);
        if (state.proc_sort_col >= 0 && static_cast<size_t>(state.proc_sort_col) < active_cols.size() &&
            state.proc_sort_dir > 0 && state.proc_sort_dir <= 2) {
            grid.set_sort_state(state.proc_sort_col, static_cast<ktui::DataGridSortDirection>(state.proc_sort_dir));
        }
    }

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

    for (size_t i = 0; i < active_cols.size(); ++i) {
        switch (kProcCols[active_cols[i]].id) {
            case ProcColId::Cpu:     grid.update_column_summary(i, fmt_percent(perf.cpu.total_utilization, 0)); break;
            case ProcColId::Memory:  grid.update_column_summary(i, fmt_percent(perf.memory.utilization_percent, 0)); break;
            case ProcColId::Disk:    grid.update_column_summary(i, fmt_percent(max_disk, 0)); break;
            case ProcColId::Network: grid.update_column_summary(i, fmt_percent(net_pct, 0)); break;
            case ProcColId::Gpu:     grid.update_column_summary(i, fmt_percent(max_gpu, 0)); break;
            default: break;
        }
    }

    // Native Task Manager parity: holding Ctrl temporarily freezes row sorting and row additions/removals
    const bool ctrl_held = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (allow_freeze && ctrl_held && !cols_changed && !state.proc_row_pids.empty()) {
        return;
    }

    if (state.proc_view_mode.get() == 1) {
        grid.set_tree_rows(build_process_hierarchy_rows(state, snap, active_cols, grid.sorted_column(), grid.sort_direction()));
    } else {
        grid.set_tree_rows(build_process_tree_rows(state, snap, active_cols, grid.sorted_column(), grid.sort_direction()));
    }
}

} // namespace

ktui::WidgetPtr build_processes_page(UiAppState& state) {
    ensure_proc_cols_init(state);
    state.proc_applied_cols_rev = state.proc_cols_rev;

    auto grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns(build_proc_grid_columns(state))
        .row_height(density_row_height(state))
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
        .header_context_menu_builder([&state](const ktui::DataGridHeaderContextMenuEvent&) -> std::vector<ktui::MenuFlyoutItem> {
            ensure_proc_cols_init(state);
            std::vector<ktui::MenuFlyoutItem> items;
            for (size_t i = 1; i < kProcColCount; ++i) {
                const bool on = state.proc_visible_cols[i];
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT(kProcCols[i].title))
                        .is_checkable(true)
                        .checked(on)
                        .on_click([&state, i, on]() {
                            state.proc_visible_cols[i] = !on;
                            ++state.proc_cols_rev;
                            state.rev.set(state.rev.get() + 1);
                            save_ui_config(state);
                        }));
            }
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem(KTMT("Select columns..."))
                .svg(menu_icons::kColumns)
                .on_click([&state]() { show_select_proc_columns_dialog(state); }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Restore default columns"))
                .svg(menu_icons::kRestart)
                .on_click([&state]() {
                    state.proc_visible_cols.clear();
                    state.proc_col_widths.clear();
                    ensure_proc_cols_init(state);
                    ++state.proc_cols_rev;
                    state.rev.set(state.rev.get() + 1);
                    save_ui_config(state);
                }));
            return items;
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
            items.push_back(ktui::MenuFlyoutItem(KTMT("End task"))
                .svg(menu_icons::kEndTask)
                .on_click([pid]() {
                    notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
                }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("End process tree"))
                .svg(menu_icons::kProcessTree)
                .on_click([pid]() {
                    notify_status(KTMT("End process tree"), ktm::ProcessController::terminate_process_tree(pid));
                }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Restart"))
                .svg(menu_icons::kRestart)
                .on_click([pid]() {
                    auto r = ktm::ProcessController::restart_process(pid);
                    notify_status(KTMT("Restart process"), r.status);
                }));

            if (hwnd != 0) {
                items.push_back(ktui::MenuFlyoutItem::separator());
                items.push_back(ktui::MenuFlyoutItem(KTMT("Switch to"))
                    .svg(menu_icons::kWindowSwitch)
                    .sub_items({
                        ktui::MenuFlyoutItem(KTMT("Switch to"))
                            .svg(menu_icons::kWindowSwitch)
                            .on_click([hwnd]() {
                                notify_status(KTMT("Switch to window"), ktm::ProcessController::switch_to_window(hwnd));
                            }),
                        ktui::MenuFlyoutItem(KTMT("Bring to front"))
                            .svg(menu_icons::kBringFront)
                            .on_click([hwnd]() {
                                notify_status(KTMT("Bring to front"), ktm::ProcessController::bring_to_front(hwnd));
                            }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Minimize"))
                            .svg(menu_icons::kMinimize)
                            .on_click([hwnd]() {
                                notify_status(KTMT("Minimize window"), ktm::ProcessController::minimize_window(hwnd));
                            }),
                        ktui::MenuFlyoutItem(KTMT("Maximize"))
                            .svg(menu_icons::kMaximize)
                            .on_click([hwnd]() {
                                notify_status(KTMT("Maximize window"), ktm::ProcessController::maximize_window(hwnd));
                            }),
                        ktui::MenuFlyoutItem::separator(),
                        ktui::MenuFlyoutItem(KTMT("Close"))
                            .svg(menu_icons::kClose)
                            .on_click([hwnd]() {
                                notify_status(KTMT("Close window"), ktm::ProcessController::close_window(hwnd));
                            })
                    }));
            }

            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
                .svg(menu_icons::kInspector)
                .on_click([&state, pid]() { show_process_inspector_dialog(state, pid); }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Go to details"))
                .svg(menu_icons::kGoTo)
                .on_click([&state, pid]() {
                    state.selected_detail_pid.set(pid);
                    state.pending_select_detail_pid = pid;
                    state.nav_selected.set("details");
                }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Efficiency mode"))
                .is_checkable(true)
                .checked(is_eff)
                .on_click([pid, is_eff]() {
                    notify_status(KTMT("Efficiency mode"), ktm::ProcessController::set_efficiency_mode(pid, !is_eff));
                }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem(KTMT("Open file location"))
                .svg(menu_icons::kFolderOpen)
                .disabled(ppath.empty())
                .on_click([ppath]() {
                    notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(ppath));
                }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Properties"))
                .svg(menu_icons::kInfo)
                .disabled(ppath.empty())
                .on_click([ppath]() {
                    notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(ppath));
                }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("Search online"))
                .svg(menu_icons::kSearch)
                .on_click([pname]() {
                    ktm::SystemController::search_online(pname);
                }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(ktui::MenuFlyoutItem(KTMT("Create memory dump"))
                .svg(menu_icons::kDump)
                .on_click([pid, pname]() { show_create_dump_flow(pid, pname); }));
            items.push_back(ktui::MenuFlyoutItem(KTMT("File lock inspector..."))
                .svg(menu_icons::kLock)
                .on_click([&state]() { show_file_lock_inspector_flow(state); }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            const int vm = state.proc_view_mode.get();
            items.push_back(ktui::MenuFlyoutItem(KTMT("View mode"))
                .svg(menu_icons::kViewMode)
                .sub_items({
                    ktui::MenuFlyoutItem(KTMT("Grouped by app")).radio(true).checked(vm == 0).on_click([&state]() { state.proc_view_mode.set(0); }),
                    ktui::MenuFlyoutItem(KTMT("Process tree (parent/child)")).radio(true).checked(vm == 1).on_click([&state]() { state.proc_view_mode.set(1); })
                }));
            return items;
        })
        .bind(state.rev, [&state](ktui::RenderDataGrid& n, uint64_t) {
            update_processes_grid(state, n, true);
        })
        .bind(state.proc_view_mode, [&state](ktui::RenderDataGrid& n, int) {
            update_processes_grid(state, n, false);
        })
        .bind(state.search_query, [&state](ktui::RenderDataGrid& n, const std::string&) {
            update_processes_grid(state, n, false);
        });

    auto node = std::move(grid);
    return node;
}

} // namespace ktm::ui
