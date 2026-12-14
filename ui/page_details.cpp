#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/win_utils.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdio>

namespace ktm::ui {

namespace {

enum class DetailColId : uint8_t {
    Name = 0,
    Pid,
    ParentPid,
    SessionId,
    Status,
    UserName,
    Cpu,
    CpuTime,
    PrivateWorkingSet,
    WorkingSet,
    PeakWorkingSet,
    CommitSize,
    VirtualSize,
    PagedPool,
    NonPagedPool,
    PageFaults,
    BasePriority,
    Threads,
    Handles,
    GdiObjects,
    UserObjects,
    IoReadOps,
    IoWriteOps,
    IoOtherOps,
    IoReadBytes,
    IoWriteBytes,
    IoOtherBytes,
    Gpu,
    GpuDedicated,
    GpuShared,
    Arch,
    Integrity,
    Elevated,
    UacVirtualization,
    DepEnabled,
    PackageName,
    Publisher,
    ImagePath,
    CommandLine,
    Description,
    Count
};

struct DetailColumnDef {
    DetailColId id;
    const char* title;
    float width;
    bool numeric;
    bool default_on;
};

constexpr DetailColumnDef kDetailCols[] = {
    {DetailColId::Name,              "Name",                    190.0f, false, true},
    {DetailColId::Pid,               "PID",                      68.0f, true,  true},
    {DetailColId::Status,            "Status",                     82.0f, false, true},
    {DetailColId::UserName,          "User name",                  135.0f, false, true},
    {DetailColId::SessionId,         "Session ID",                  68.0f, true,  false},
    {DetailColId::ParentPid,         "Parent PID",                   72.0f, true,  false},
    {DetailColId::Cpu,               "CPU",                      58.0f, true,  true},
    {DetailColId::CpuTime,           "CPU time",                 92.0f, true,  false},
    {DetailColId::PrivateWorkingSet, "Memory (active private working set)",  145.0f, true,  true},
    {DetailColId::WorkingSet,        "Working set (memory)",            112.0f, true,  false},
    {DetailColId::PeakWorkingSet,    "Peak working set (memory)",        124.0f, true,  false},
    {DetailColId::CommitSize,        "Commit size",                104.0f, true,  false},
    {DetailColId::VirtualSize,       "Virtual size",                104.0f, true,  false},
    {DetailColId::PagedPool,         "Paged pool",               98.0f, true,  false},
    {DetailColId::NonPagedPool,      "Non-paged pool",            104.0f, true,  false},
    {DetailColId::PageFaults,        "Page faults",                 96.0f, true,  false},
    {DetailColId::BasePriority,      "Base priority",               88.0f, false, false},
    {DetailColId::Handles,           "Handles",                     72.0f, true,  true},
    {DetailColId::Threads,           "Threads",                     64.0f, true,  true},
    {DetailColId::UserObjects,       "USER objects",                84.0f, true,  false},
    {DetailColId::GdiObjects,        "GDI objects",                 82.0f, true,  false},
    {DetailColId::IoReadOps,         "I/O reads",                 92.0f, true,  false},
    {DetailColId::IoWriteOps,        "I/O writes",                 92.0f, true,  false},
    {DetailColId::IoOtherOps,        "I/O other",                 92.0f, true,  false},
    {DetailColId::IoReadBytes,       "I/O read bytes",            110.0f, true,  false},
    {DetailColId::IoWriteBytes,      "I/O write bytes",            110.0f, true,  false},
    {DetailColId::IoOtherBytes,      "I/O other bytes",            110.0f, true,  false},
    {DetailColId::Gpu,               "GPU",                      68.0f, true,  false},
    {DetailColId::GpuDedicated,      "Dedicated GPU memory",           116.0f, true,  false},
    {DetailColId::GpuShared,         "Shared GPU memory",           116.0f, true,  false},
    {DetailColId::Arch,              "Architecture",                 72.0f, false, true},
    {DetailColId::Integrity,         "Integrity",                   82.0f, false, true},
    {DetailColId::Elevated,          "Elevated",                   68.0f, false, false},
    {DetailColId::UacVirtualization, "UAC virtualization",               90.0f, false, false},
    {DetailColId::DepEnabled,        "Data Execution Prevention",            100.0f, false, false},
    {DetailColId::PackageName,       "Package name",              220.0f, false, false},
    {DetailColId::Publisher,         "Publisher",                  160.0f, false, false},
    {DetailColId::ImagePath,         "Image path name",            280.0f, false, false},
    {DetailColId::CommandLine,       "Command line",                  320.0f, false, false},
    {DetailColId::Description,       "Description",                    200.0f, false, true},
};

constexpr size_t kDetailColCount = sizeof(kDetailCols) / sizeof(kDetailCols[0]);

void ensure_detail_cols_init(UiAppState& state) {
    if (state.detail_visible_cols.size() != kDetailColCount) {
        state.detail_visible_cols.resize(kDetailColCount);
        for (size_t i = 0; i < kDetailColCount; ++i) {
            state.detail_visible_cols[i] = kDetailCols[i].default_on;
        }
    }
    state.detail_visible_cols[0] = true; // Name always visible
    if (state.detail_col_widths.size() != kDetailColCount) {
        state.detail_col_widths.resize(kDetailColCount);
        for (size_t i = 0; i < kDetailColCount; ++i) {
            state.detail_col_widths[i] = kDetailCols[i].width;
        }
    }
}

std::vector<size_t> active_detail_col_indices(const UiAppState& state) {
    std::vector<size_t> out;
    out.push_back(0); // Name
    for (size_t i = 1; i < kDetailColCount && i < state.detail_visible_cols.size(); ++i) {
        if (state.detail_visible_cols[i]) out.push_back(i);
    }
    return out;
}

std::vector<ktui::DataGridColumn> build_detail_grid_columns(const UiAppState& state) {
    std::vector<ktui::DataGridColumn> cols;
    auto indices = active_detail_col_indices(state);
    cols.reserve(indices.size());
    for (size_t idx : indices) {
        const auto& d = kDetailCols[idx];
        float w = (idx < state.detail_col_widths.size() && state.detail_col_widths[idx] >= 36.0f)
                      ? state.detail_col_widths[idx]
                      : d.width;
        ktui::DataGridColumn c(KTMT(d.title));
        c.width(w).sortable(true).numeric(d.numeric);
        cols.push_back(std::move(c));
    }
    return cols;
}

std::string lower_copy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

const char* prio_label(ktm::ProcessPriority p) noexcept {
    switch (p) {
        case ktm::ProcessPriority::Realtime:    return KTMT("Realtime");
        case ktm::ProcessPriority::High:        return KTMT("High");
        case ktm::ProcessPriority::AboveNormal: return KTMT("Above normal");
        case ktm::ProcessPriority::Normal:      return KTMT("Normal");
        case ktm::ProcessPriority::BelowNormal: return KTMT("Below normal");
        case ktm::ProcessPriority::Idle:        return KTMT("Low");
        default:                                return "-";
    }
}

std::string short_user_name(const std::string& full) {
    if (full.empty()) return "-";
    const size_t slash = full.find_last_of('\\');
    if (slash != std::string::npos && slash + 1 < full.size()) {
        return full.substr(slash + 1);
    }
    return full;
}

std::string format_detail_cell(const ktm::ProcessInfo& p, DetailColId id) {
    char buf[32]{};
    switch (id) {
        case DetailColId::Name:              return p.name;
        case DetailColId::Pid:               return std::to_string(p.pid);
        case DetailColId::ParentPid:         return std::to_string(p.parent_pid);
        case DetailColId::SessionId:         return std::to_string(p.session_id);
        case DetailColId::Status:            return proc_status_label(p.status);
        case DetailColId::UserName:          return short_user_name(p.user_name);
        case DetailColId::Cpu:
            std::snprintf(buf, sizeof(buf), "%02d", static_cast<int>(p.cpu_percent + 0.5));
            return buf;
        case DetailColId::CpuTime:           return fmt_cpu_time(p.cpu_time_100ns);
        case DetailColId::PrivateWorkingSet: return fmt_bytes(p.private_working_set_bytes);
        case DetailColId::WorkingSet:        return fmt_bytes(p.working_set_bytes);
        case DetailColId::PeakWorkingSet:    return fmt_bytes(p.peak_working_set_bytes);
        case DetailColId::CommitSize:        return fmt_bytes(p.commit_bytes);
        case DetailColId::VirtualSize:       return fmt_bytes(p.virtual_size_bytes);
        case DetailColId::PagedPool:         return fmt_bytes(p.paged_pool_bytes);
        case DetailColId::NonPagedPool:      return fmt_bytes(p.non_paged_pool_bytes);
        case DetailColId::PageFaults:        return std::to_string(p.page_fault_count);
        case DetailColId::BasePriority:      return prio_label(p.priority);
        case DetailColId::Threads:           return std::to_string(p.thread_count);
        case DetailColId::Handles:           return std::to_string(p.handle_count);
        case DetailColId::GdiObjects:        return std::to_string(p.gdi_object_count);
        case DetailColId::UserObjects:       return std::to_string(p.user_object_count);
        case DetailColId::IoReadOps:         return std::to_string(p.io_read_ops);
        case DetailColId::IoWriteOps:        return std::to_string(p.io_write_ops);
        case DetailColId::IoOtherOps:        return std::to_string(p.io_other_ops);
        case DetailColId::IoReadBytes:       return fmt_bytes(p.io_read_bytes);
        case DetailColId::IoWriteBytes:      return fmt_bytes(p.io_write_bytes);
        case DetailColId::IoOtherBytes:      return fmt_bytes(p.io_other_bytes);
        case DetailColId::Gpu:               return fmt_percent(p.gpu_percent);
        case DetailColId::GpuDedicated:      return fmt_bytes(p.gpu_dedicated_bytes);
        case DetailColId::GpuShared:         return fmt_bytes(p.gpu_shared_bytes);
        case DetailColId::Arch:              return arch_label(p.arch);
        case DetailColId::Integrity:         return integrity_label(p.integrity);
        case DetailColId::Elevated:          return p.is_elevated ? KTMT("Yes") : KTMT("No");
        case DetailColId::UacVirtualization: return p.is_uac_virtualized ? KTMT("Enabled") : KTMT("Disabled");
        case DetailColId::DepEnabled:        return p.dep_enabled ? KTMT("Enabled") : KTMT("Disabled");
        case DetailColId::PackageName:       return p.package_full_name;
        case DetailColId::Publisher:         return p.publisher;
        case DetailColId::ImagePath:         return p.image_path;
        case DetailColId::CommandLine:       return p.command_line;
        case DetailColId::Description:       return p.display_name;
        default:                             return "";
    }
}

int compare_detail_col(const ktm::ProcessInfo& a, const ktm::ProcessInfo& b, DetailColId id) {
    auto cmp_u64 = [](uint64_t x, uint64_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
    auto cmp_dbl = [](double x, double y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
    auto cmp_str = [](const std::string& x, const std::string& y) {
        return ktm::win::compare_strings_native(x, y);
    };

    switch (id) {
        case DetailColId::Name:              return cmp_str(a.name, b.name);
        case DetailColId::Pid:               return cmp_u64(a.pid, b.pid);
        case DetailColId::ParentPid:         return cmp_u64(a.parent_pid, b.parent_pid);
        case DetailColId::SessionId:         return cmp_u64(a.session_id, b.session_id);
        case DetailColId::Status:            return cmp_u64(static_cast<uint64_t>(a.status), static_cast<uint64_t>(b.status));
        case DetailColId::UserName:          return cmp_str(short_user_name(a.user_name), short_user_name(b.user_name));
        case DetailColId::Cpu:               return cmp_dbl(a.cpu_percent, b.cpu_percent);
        case DetailColId::CpuTime:           return cmp_u64(a.cpu_time_100ns, b.cpu_time_100ns);
        case DetailColId::PrivateWorkingSet: return cmp_u64(a.private_working_set_bytes, b.private_working_set_bytes);
        case DetailColId::WorkingSet:        return cmp_u64(a.working_set_bytes, b.working_set_bytes);
        case DetailColId::PeakWorkingSet:    return cmp_u64(a.peak_working_set_bytes, b.peak_working_set_bytes);
        case DetailColId::CommitSize:        return cmp_u64(a.commit_bytes, b.commit_bytes);
        case DetailColId::VirtualSize:       return cmp_u64(a.virtual_size_bytes, b.virtual_size_bytes);
        case DetailColId::PagedPool:         return cmp_u64(a.paged_pool_bytes, b.paged_pool_bytes);
        case DetailColId::NonPagedPool:      return cmp_u64(a.non_paged_pool_bytes, b.non_paged_pool_bytes);
        case DetailColId::PageFaults:        return cmp_u64(a.page_fault_count, b.page_fault_count);
        case DetailColId::BasePriority:      return cmp_u64(static_cast<uint64_t>(a.base_priority + 64), static_cast<uint64_t>(b.base_priority + 64));
        case DetailColId::Threads:           return cmp_u64(a.thread_count, b.thread_count);
        case DetailColId::Handles:           return cmp_u64(a.handle_count, b.handle_count);
        case DetailColId::GdiObjects:        return cmp_u64(a.gdi_object_count, b.gdi_object_count);
        case DetailColId::UserObjects:       return cmp_u64(a.user_object_count, b.user_object_count);
        case DetailColId::IoReadOps:         return cmp_u64(a.io_read_ops, b.io_read_ops);
        case DetailColId::IoWriteOps:        return cmp_u64(a.io_write_ops, b.io_write_ops);
        case DetailColId::IoOtherOps:        return cmp_u64(a.io_other_ops, b.io_other_ops);
        case DetailColId::IoReadBytes:       return cmp_u64(a.io_read_bytes, b.io_read_bytes);
        case DetailColId::IoWriteBytes:      return cmp_u64(a.io_write_bytes, b.io_write_bytes);
        case DetailColId::IoOtherBytes:      return cmp_u64(a.io_other_bytes, b.io_other_bytes);
        case DetailColId::Gpu:               return cmp_dbl(a.gpu_percent, b.gpu_percent);
        case DetailColId::GpuDedicated:      return cmp_u64(a.gpu_dedicated_bytes, b.gpu_dedicated_bytes);
        case DetailColId::GpuShared:         return cmp_u64(a.gpu_shared_bytes, b.gpu_shared_bytes);
        case DetailColId::Arch:              return cmp_u64(static_cast<uint64_t>(a.arch), static_cast<uint64_t>(b.arch));
        case DetailColId::Integrity:         return cmp_u64(static_cast<uint64_t>(a.integrity), static_cast<uint64_t>(b.integrity));
        case DetailColId::Elevated:          return cmp_u64(a.is_elevated ? 1 : 0, b.is_elevated ? 1 : 0);
        case DetailColId::UacVirtualization: return cmp_u64(a.is_uac_virtualized ? 1 : 0, b.is_uac_virtualized ? 1 : 0);
        case DetailColId::DepEnabled:        return cmp_u64(a.dep_enabled ? 1 : 0, b.dep_enabled ? 1 : 0);
        case DetailColId::PackageName:       return cmp_str(a.package_full_name, b.package_full_name);
        case DetailColId::Publisher:         return cmp_str(a.publisher, b.publisher);
        case DetailColId::ImagePath:         return cmp_str(a.image_path, b.image_path);
        case DetailColId::CommandLine:       return cmp_str(a.command_line, b.command_line);
        case DetailColId::Description:       return cmp_str(a.display_name, b.display_name);
        default:                             return 0;
    }
}

// 1:1 Windows 11 Task Manager "Select columns" (Select Columns) modal dialog
void show_select_columns_dialog(UiAppState& state) {
    if (!state.window) return;
    ensure_detail_cols_init(state);

    auto draft = std::make_shared<std::vector<bool>>(state.detail_visible_cols);

    std::vector<ktui::WidgetPtr> checks;
    checks.reserve(kDetailColCount - 1);
    for (size_t i = 1; i < kDetailColCount; ++i) {
        checks.push_back(
            ktui::Checkbox(KTMT(kDetailCols[i].title))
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

    ktui::ContentDialog(KTMT("Select columns"))
        .content(KTMT("Choose the columns to show in the table."))
        .content_widget(std::move(body))
        .primary_button(KTMT("OK"))
        .secondary_button(KTMT("Restore defaults"))
        .close_button(KTMT("Cancel"))
        .width(360.0f)
        .on_result([&state, draft](ktui::ContentDialogResult res) {
            if (res == ktui::ContentDialogResult::Primary) {
                state.detail_visible_cols = *draft;
                state.detail_visible_cols[0] = true;
                ++state.detail_cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            } else if (res == ktui::ContentDialogResult::Secondary) {
                state.detail_visible_cols.clear();
                ensure_detail_cols_init(state);
                ++state.detail_cols_rev;
                state.rev.set(state.rev.get() + 1);
                save_ui_config(state);
            }
        })
        .show();
}

void update_details_grid(UiAppState& state, ktui::RenderDataGrid& grid, bool allow_freeze) {
    if (!state.snapshot) return;
    ensure_detail_cols_init(state);

    const bool cols_changed = (state.detail_applied_cols_rev != state.detail_cols_rev);
    auto active_cols = active_detail_col_indices(state);
    if (!cols_changed) {
        const auto& widths = grid.column_widths();
        if (widths.size() == active_cols.size()) {
            for (size_t i = 0; i < active_cols.size(); ++i) {
                state.detail_col_widths[active_cols[i]] = widths[i];
            }
        }
        const int cur_scol = grid.sorted_column();
        if (cur_scol >= 0 && static_cast<size_t>(cur_scol) < active_cols.size()) {
            state.detail_sort_col = static_cast<int>(kDetailCols[active_cols[static_cast<size_t>(cur_scol)]].id);
        } else {
            state.detail_sort_col = -1;
        }
        state.detail_sort_dir = static_cast<int>(grid.sort_direction());
    } else {
        grid.set_columns(build_detail_grid_columns(state));
        state.detail_applied_cols_rev = state.detail_cols_rev;
        active_cols = active_detail_col_indices(state);
        int mapped_vis_col = -1;
        if (state.detail_sort_col >= 0) {
            for (size_t i = 0; i < active_cols.size(); ++i) {
                if (static_cast<int>(kDetailCols[active_cols[i]].id) == state.detail_sort_col) {
                    mapped_vis_col = static_cast<int>(i);
                    break;
                }
            }
        }
        if (mapped_vis_col >= 0 && state.detail_sort_dir > 0 && state.detail_sort_dir <= 2) {
            grid.set_sort_state(mapped_vis_col, static_cast<ktui::DataGridSortDirection>(state.detail_sort_dir));
        }
    }

    // Native Task Manager parity: hold Ctrl to freeze list ordering & additions/removals
    const bool ctrl_held = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (allow_freeze && ctrl_held && !cols_changed && !state.detail_row_pids.empty() &&
        state.pending_select_detail_pid == 0) {
        return;
    }

    const auto& snap = *state.snapshot;

    const int scol = grid.sorted_column();
    const auto sdir = grid.sort_direction();
    const bool has_sort = (scol >= 0 && static_cast<size_t>(scol) < active_cols.size() &&
                           sdir != ktui::DataGridSortDirection::None);
    const DetailColId sort_col_id = has_sort ? kDetailCols[active_cols[static_cast<size_t>(scol)]].id : DetailColId::Name;
    const bool descending = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

    const std::string q = lower_copy(state.search_query.get());
    std::vector<const ktm::ProcessInfo*> list;
    list.reserve(snap.processes.size());
    for (const auto& p : snap.processes) {
        if (!q.empty()) {
            bool match = lower_copy(p.name).find(q) != std::string::npos ||
                         lower_copy(p.display_name).find(q) != std::string::npos ||
                         lower_copy(p.user_name).find(q) != std::string::npos ||
                         std::to_string(p.pid).find(q) != std::string::npos ||
                         lower_copy(p.command_line).find(q) != std::string::npos;
            if (!match) continue;
        }
        list.push_back(&p);
    }

    std::stable_sort(list.begin(), list.end(), [&](const ktm::ProcessInfo* a, const ktm::ProcessInfo* b) {
        int ord = compare_detail_col(*a, *b, sort_col_id);
        if (ord == 0) ord = compare_detail_col(*a, *b, DetailColId::Pid);
        return descending ? (ord > 0) : (ord < 0);
    });

    state.detail_row_pids.clear();
    state.detail_row_pids.reserve(list.size());
    state.detail_row_icons->clear();

    std::vector<ktui::DataGridRow> rows;
    rows.reserve(list.size());

    for (const auto* p : list) {
        state.detail_row_pids.push_back(p->pid);
        std::string rid = "det:" + std::to_string(p->pid);
        (*state.detail_row_icons)[rid] = resolve_row_icon(state.engine.icon_cache(), p->image_path);

        std::vector<std::string> cells;
        cells.reserve(active_cols.size());
        for (size_t cidx : active_cols) {
            cells.push_back(format_detail_cell(*p, kDetailCols[cidx].id));
        }
        ktui::DataGridRow r(std::move(cells));
        r.id(std::move(rid));
        r.icon_svg("M0 0");
        rows.push_back(std::move(r));
    }

    grid.set_tree_rows(std::move(rows));

    if (state.pending_select_detail_pid != 0) {
        const uint32_t target = state.pending_select_detail_pid;
        if (grid.select_row_by_id("det:" + std::to_string(target), true)) {
            state.selected_detail_pid.set(target);
            state.pending_select_detail_pid = 0;
        }
    }
}

} // namespace

ktui::WidgetPtr build_details_page(UiAppState& state) {
    ensure_detail_cols_init(state);
    state.detail_applied_cols_rev = state.detail_cols_rev;

    auto grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns(build_detail_grid_columns(state))
        .row_height(density_row_height(state))
        .tabular_nums(true)
        .style(RealIconDataGridStyle(state.detail_row_icons))
        .on_row_selected([&state](size_t idx) {
            if (idx < state.detail_row_pids.size()) {
                state.selected_detail_pid.set(state.detail_row_pids[idx]);
            }
        })
        .header_context_menu_builder([&state](const ktui::DataGridHeaderContextMenuEvent&) -> std::vector<ktui::MenuFlyoutItem> {
            return {
                ktui::MenuFlyoutItem(KTMT("Select columns..."))
                    .svg(menu_icons::kColumns)
                    .on_click([&state]() { show_select_columns_dialog(state); }),
                ktui::MenuFlyoutItem(KTMT("Restore default columns"))
                    .svg(menu_icons::kRestart)
                    .on_click([&state]() {
                        state.detail_visible_cols.clear();
                        state.detail_col_widths.clear();
                        ensure_detail_cols_init(state);
                        ++state.detail_cols_rev;
                        state.rev.set(state.rev.get() + 1);
                        save_ui_config(state);
                    })
            };
        })
        .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            uint32_t pid = state.selected_detail_pid.get();
            if (ev.grid && ev.orig_row >= 0 &&
                static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                if (rid.rfind("det:", 0) == 0) {
                    pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10));
                    state.selected_detail_pid.set(pid);
                }
            } else if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.detail_row_pids.size()) {
                pid = state.detail_row_pids[static_cast<size_t>(ev.vis_row)];
                state.selected_detail_pid.set(pid);
            }
            if (pid == 0 || !state.snapshot) {
                return {};
            }

            const auto* proc = ktm::SnapshotQuery::find_process_by_pid(*state.snapshot, pid);
            std::string pname = proc ? proc->name : ("PID " + std::to_string(pid));
            std::string ppath = proc ? proc->image_path : "";
            bool is_eff = proc ? proc->is_efficiency_mode : false;
            bool is_uac = proc ? proc->is_uac_virtualized : false;
            auto cur_prio = proc ? proc->priority : ktm::ProcessPriority::Unknown;

            auto make_prio_item = [&](const char* label, ktm::ProcessPriority p) {
                return ktui::MenuFlyoutItem(label)
                    .is_radio(true)
                    .checked(cur_prio == p)
                    .on_click([pid, p]() {
                        notify_status(KTMT("Set priority"), ktm::ProcessController::set_priority(pid, p));
                    });
            };

            return {
                ktui::MenuFlyoutItem(KTMT("End task"))
                    .svg(menu_icons::kEndTask)
                    .on_click([pid]() {
                        notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
                    }),
                ktui::MenuFlyoutItem(KTMT("End process tree"))
                    .svg(menu_icons::kProcessTree)
                    .on_click([pid]() { notify_status(KTMT("End process tree"), ktm::ProcessController::terminate_process_tree(pid)); }),
                ktui::MenuFlyoutItem(KTMT("Suspend"))
                    .svg(menu_icons::kPause)
                    .on_click([pid]() {
                        notify_status(KTMT("Suspend process"), ktm::ProcessController::suspend_process(pid));
                    }),
                ktui::MenuFlyoutItem(KTMT("Resume"))
                    .svg(menu_icons::kPlay)
                    .on_click([pid]() {
                        notify_status(KTMT("Resume process"), ktm::ProcessController::resume_process(pid));
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(
                        is_process_monitored(state, pid) ? KTMT("Open process monitor") : KTMT("Monitor process"))
                    .svg(menu_icons::kChart)
                    .on_click([&state, pid]() { start_monitoring_process(state, pid); }),
                ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
                    .svg(menu_icons::kInspector)
                    .on_click([&state, pid]() { show_process_inspector_dialog(state, pid); }),
                ktui::MenuFlyoutItem(KTMT("Open file location"))
                    .svg(menu_icons::kFolderOpen)
                    .disabled(ppath.empty())
                    .on_click([ppath]() { notify_status(KTMT("Open file location"), ktm::ProcessController::open_file_location(ppath)); }),
                ktui::MenuFlyoutItem(KTMT("Go to service"))
                    .svg(menu_icons::kGoTo)
                    .on_click([&state, pid]() {
                        state.pending_select_service_pid = pid;
                        state.nav_selected.set("services");
                    }),
                ktui::MenuFlyoutItem(KTMT("Properties"))
                    .svg(menu_icons::kInfo)
                    .disabled(ppath.empty())
                    .on_click([ppath]() {
                        notify_status(KTMT("Properties"), ktm::ProcessController::show_file_properties(ppath));
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Set priority"))
                    .svg(menu_icons::kPriority)
                    .sub_items({
                        make_prio_item(KTMT("Realtime"), ktm::ProcessPriority::Realtime),
                        make_prio_item(KTMT("High"), ktm::ProcessPriority::High),
                        make_prio_item(KTMT("Above normal"), ktm::ProcessPriority::AboveNormal),
                        make_prio_item(KTMT("Normal"), ktm::ProcessPriority::Normal),
                        make_prio_item(KTMT("Below normal"), ktm::ProcessPriority::BelowNormal),
                        make_prio_item(KTMT("Low"), ktm::ProcessPriority::Idle)
                    }),
                ktui::MenuFlyoutItem(KTMT("Set affinity"))
                    .svg(menu_icons::kChip)
                    .on_click([&state, pid, pname]() { show_set_affinity_dialog(state, pid, pname); }),
                ktui::MenuFlyoutItem(KTMT("Efficiency mode"))
                    .is_checkable(true)
                    .checked(is_eff)
                    .on_click([pid, is_eff]() {
                        notify_status(KTMT("Efficiency mode"), ktm::ProcessController::set_efficiency_mode(pid, !is_eff));
                    }),
                ktui::MenuFlyoutItem(KTMT("UAC virtualization"))
                    .is_checkable(true)
                    .checked(is_uac)
                    .on_click([pid, is_uac]() {
                        notify_status(KTMT("UAC virtualization"), ktm::ProcessController::set_uac_virtualization(pid, !is_uac));
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(KTMT("Analyze wait chain"))
                    .svg(menu_icons::kWaitChain)
                    .on_click([pid, pname]() { show_wait_chain_dialog(pid, pname); }),
                ktui::MenuFlyoutItem(KTMT("Create dump file"))
                    .svg(menu_icons::kDump)
                    .on_click([pid, pname]() { show_create_dump_flow(pid, pname); }),
                ktui::MenuFlyoutItem(KTMT("File lock inspector..."))
                    .svg(menu_icons::kLock)
                    .on_click([&state]() { show_file_lock_inspector_flow(state); })
            };
        })
        .bind(state.rev, [&state](ktui::RenderDataGrid& n, uint64_t) {
            update_details_grid(state, n, true);
        })
        .bind(state.search_query, [&state](ktui::RenderDataGrid& n, const std::string&) {
            update_details_grid(state, n, false);
        });

    return std::move(grid);
}

} // namespace ktm::ui
