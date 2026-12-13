#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstdio>
#include <thread>

namespace ktm::ui {

namespace {

std::string lower_copy(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool is_wsl_nav_id(const std::string& id) {
    return id == "wsl" || id.rfind("wsl:", 0) == 0;
}

std::string format_mem_size(uint64_t bytes, int unit_idx) {
    const double base = (unit_idx == 2) ? 1000.0 : 1024.0;
    const char* kb_u = (unit_idx == 1) ? "KiB" : "KB";
    const char* mb_u = (unit_idx == 1) ? "MiB" : "MB";
    const char* gb_u = (unit_idx == 1) ? "GiB" : "GB";
    const double v = static_cast<double>(bytes);
    char buf[48];
    if (v >= base * base * base) {
        std::snprintf(buf, sizeof(buf), "%.2f %s", v / (base * base * base), gb_u);
    } else if (v >= base * base) {
        std::snprintf(buf, sizeof(buf), "%.1f %s", v / (base * base), mb_u);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f %s", v / base, kb_u);
    }
    return buf;
}

std::string format_linux_state(char st) {
    switch (st) {
        case 'R': return "Running";
        case 'S': return "Sleeping";
        case 'D': return "Disk sleep";
        case 'T':
        case 't': return "Stopped";
        case 'Z': return "Zombie";
        case 'I': return "Idle";
        default:  return std::string(1, st);
    }
}

std::string format_uid(uint32_t uid) {
    if (uid == 0) return "root";
    if (uid == 1000) return "1000";
    return std::to_string(uid);
}

std::string format_pct(double pct) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", pct);
    return buf;
}

ktui::DataGridCellMeta wsl_heat_cell(double val, double max_val) {
    ktui::DataGridCellMeta meta{};
    if (val <= 0.0 || max_val <= 0.0) return meta;
    const double ratio = std::clamp(val / max_val, 0.0, 1.0);
    if (ratio < 0.02) return meta;
    meta.heat = static_cast<float>(ratio);
    return meta;
}

std::string build_wsl_summary_text(const UiAppState& state) {
    const auto& s = state.wsl_snapshot;
    if (!s.hvsocket_connected) {
        if (!s.error_message.empty()) {
            return "正在连接 AF_HYPERV: " + s.error_message;
        }
        return "正在通过 AF_HYPERV 连接 WSL 2 内核...";
    }
    const int unit = state.byte_unit_idx.get();
    char cpu_buf[32];
    std::snprintf(cpu_buf, sizeof(cpu_buf), "%.1f%%", s.cpu_percent);
    std::string text = "AF_HYPERV 已连接  |  CPU: ";
    text += cpu_buf;
    text += " (" + std::to_string(s.ncpu) + " 核)  |  VM 已用: ";
    text += format_mem_size(s.mem_used_bytes, unit) + " / " + format_mem_size(s.mem_total_bytes, unit);
    text += "  |  缓存: " + format_mem_size(s.mem_cache_bytes, unit);
    if (s.vmmem_working_set_bytes > 0) {
        text += "  |  宿主机 vmmem: " + format_mem_size(s.vmmem_working_set_bytes, unit);
    }
    return text;
}

void update_wsl_grid_rows(UiAppState& state, ktui::RenderDataGrid& grid, const std::string& filter_distro) {
    const auto& procs = state.wsl_snapshot.processes;
    const std::string q = lower_copy(state.search_query.get());

    std::vector<const ktm::WslProcessInfo*> list;
    list.reserve(procs.size());
    uint64_t max_mem = 1;
    for (const auto& p : procs) {
        if (!filter_distro.empty() && p.distro != filter_distro) {
            continue;
        }
        if (!q.empty()) {
            const bool match =
                lower_copy(p.comm).find(q) != std::string::npos ||
                lower_copy(p.cmdline).find(q) != std::string::npos ||
                lower_copy(p.distro).find(q) != std::string::npos ||
                std::to_string(p.pid).find(q) != std::string::npos;
            if (!match) continue;
        }
        if (p.rss_bytes > max_mem) max_mem = p.rss_bytes;
        list.push_back(&p);
    }

    const int scol = grid.sorted_column();
    const auto sdir = grid.sort_direction();
    const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
    const int col = has_sort ? scol : state.wsl_sort_col;
    const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : (state.wsl_sort_dir != 0);

    std::stable_sort(list.begin(), list.end(), [&](const ktm::WslProcessInfo* a, const ktm::WslProcessInfo* b) {
        int ord = 0;
        auto cmp_u64 = [](uint64_t x, uint64_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
        auto cmp_dbl = [](double x, double y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
        auto cmp_str = [](const std::string& x, const std::string& y) {
            return ktm::win::compare_strings_native(x, y);
        };
        switch (col) {
            case 0: ord = cmp_str(a->comm, b->comm); break;
            case 1: ord = cmp_str(a->distro, b->distro); break;
            case 2: ord = cmp_u64(a->pid, b->pid); break;
            case 3: ord = cmp_u64(a->uid, b->uid); break;
            case 4: ord = cmp_dbl(a->cpu_percent, b->cpu_percent); break;
            case 5: ord = cmp_u64(a->rss_bytes, b->rss_bytes); break;
            case 6: ord = (a->state < b->state) ? -1 : ((a->state > b->state) ? 1 : 0); break;
            case 7: ord = cmp_str(a->cmdline, b->cmdline); break;
            default: break;
        }
        if (ord == 0) ord = cmp_u64(a->pid, b->pid);
        return desc ? (ord > 0) : (ord < 0);
    });

    state.wsl_sorted_items.clear();
    state.wsl_sorted_items.reserve(list.size());

    const int unit = state.byte_unit_idx.get();
    std::vector<ktui::DataGridRow> rows;
    rows.reserve(list.size());
    for (const auto* p : list) {
        state.wsl_sorted_items.push_back(*p);
        std::string display_name = p->comm;
        if (p->pid == 1) display_name += " [PID 1]";

        ktui::DataGridRow r({
            std::move(display_name),
            p->distro,
            std::to_string(p->pid),
            format_uid(p->uid),
            format_pct(p->cpu_percent),
            format_mem_size(p->rss_bytes, unit),
            format_linux_state(p->state),
            p->cmdline
        });
        r.id("wsl:" + std::to_string(p->pid));
        std::vector<ktui::DataGridCellMeta> metas(8);
        metas[4] = wsl_heat_cell(p->cpu_percent, 25.0);
        metas[5] = wsl_heat_cell(static_cast<double>(p->rss_bytes), static_cast<double>(max_mem));
        r.cell_meta(std::move(metas));
        rows.push_back(std::move(r));
    }

    grid.set_tree_rows(std::move(rows));
}

std::string running_distro_signature(const std::vector<ktm::WslDistroInfo>& distros) {
    std::string sig;
    for (const auto& d : distros) {
        if (d.version == 2 && d.is_running) {
            sig += d.name;
            sig.push_back('|');
        }
    }
    return sig;
}

} // namespace

void update_wsl_state(UiAppState& state, const ktm::SnapshotPtr& snap) {
    uint64_t vmmem_ws = 0;
    bool has_vmmem = false;
    if (snap) {
        for (const auto& p : snap->processes) {
            const std::string ln = lower_copy(p.name);
            if (ln == "vmmem" || ln == "vmmem.exe" || ln == "vmmemwsl" || ln == "vmmemwsl.exe") {
                has_vmmem = true;
                vmmem_ws += p.working_set_bytes;
            }
        }
    }

    const auto now = std::chrono::steady_clock::now();
    const bool on_wsl_page = is_wsl_nav_id(state.nav_selected.get());
    if (!on_wsl_page) {
        state.wsl_manager.disconnect();
    }

    const auto probe_interval = on_wsl_page ? std::chrono::milliseconds(1500)
                                            : std::chrono::milliseconds(2000);
    if (!state.wsl_probe_inflight &&
        (state.wsl_last_probe_time.time_since_epoch().count() == 0 ||
         (now - state.wsl_last_probe_time) >= probe_interval)) {
        state.wsl_probe_inflight = true;
        state.wsl_last_probe_time = now;

        auto weak_st = state.weak_from_this();
        const bool elevated = ktm::SystemController::is_elevated();

        std::thread([weak_st, has_vmmem, vmmem_ws, on_wsl_page, elevated]() {
            auto probe = ktm::WslManager::probe_wsl2_status(has_vmmem);
            ktm::WslSnapshot snap_wsl;
            bool collected = false;
            if (on_wsl_page) {
                if (!elevated) {
                    snap_wsl.requires_elevation = true;
                    snap_wsl.wsl2_running = probe.wsl2_running;
                    snap_wsl.vmmem_working_set_bytes = vmmem_ws;
                    snap_wsl.distros = probe.distros;
                    collected = true;
                } else if (auto st = weak_st.lock()) {
                    if (probe.wsl2_running || has_vmmem) {
                        snap_wsl = st->wsl_manager.collect_snapshot(vmmem_ws, probe.distros);
                    } else {
                        snap_wsl.wsl2_running = false;
                        snap_wsl.distros = probe.distros;
                    }
                    collected = true;
                }
            }

            if (auto st = weak_st.lock()) {
                if (st->app) {
                    st->app->dispatcher().post_task([weak_st, probe = std::move(probe),
                                                     snap_wsl = std::move(snap_wsl), collected]() mutable {
                        auto s = weak_st.lock();
                        if (!s) return;
                        s->wsl_probe_inflight = false;

                        const std::string old_sig = running_distro_signature(s->wsl_distros);
                        const std::string new_sig = running_distro_signature(probe.distros);
                        s->wsl_distros = std::move(probe.distros);

                        const auto tnow = std::chrono::steady_clock::now();
                        if (probe.wsl2_running) {
                            s->wsl_has_zero_since = false;
                            if (!s->wsl_nav_visible.get()) {
                                s->wsl_nav_visible.set(true);
                            } else if (old_sig != new_sig) {
                                s->wsl_menu_rev.set(s->wsl_menu_rev.get() + 1);
                            }
                        } else {
                            if (s->wsl_nav_visible.get()) {
                                if (!s->wsl_has_zero_since) {
                                    s->wsl_has_zero_since = true;
                                    s->wsl_zero_since = tnow;
                                } else if ((tnow - s->wsl_zero_since) >= std::chrono::milliseconds(2500)) {
                                    s->wsl_has_zero_since = false;
                                    s->wsl_nav_visible.set(false);
                                    s->wsl_manager.disconnect();
                                }
                            }
                        }

                        if (collected) {
                            s->wsl_snapshot = std::move(snap_wsl);
                            s->wsl_rev.set(s->wsl_rev.get() + 1);
                        }
                    });
                } else {
                    st->wsl_probe_inflight = false;
                }
            }
        }).detach();
    }
}

ktui::WidgetPtr build_wsl_page(UiAppState& state, const std::string& distro_name) {
    const bool elevated = ktm::SystemController::is_elevated();
    const std::string page_title = distro_name.empty() ? "WSL 2 进程与资源管理" : (distro_name + " (WSL 2)");

    if (!elevated) {
        return ktui::VStack {
            ktui::SettingsCard(page_title + " — 需要管理员权限")
                .description("KTaskManager 通过 Hyper-V Socket (AF_HYPERV) 直连 WSL 2 内核以零轮询开销采集全部发行版进程与内存。此系统通道需要以管理员身份运行。")
                .child(
                    ktui::Button("以管理员身份重新启动")
                        .variant(ktui::ButtonVariant::Accent)
                        .on_click([&state]() {
                            relaunch_self_as_admin(state);
                        })
                )
        }
        .padding(24.0f)
        .spacing(12.0f)
        .align_items(ktui::AlignItems::Stretch);
    }

    // Defer immediate probe refresh to next dispatcher tick (after nav_selected is committed)
    if (state.app) {
        auto weak_st = state.weak_from_this();
        state.app->dispatcher().post_task([weak_st]() {
            if (auto s = weak_st.lock()) {
                s->wsl_last_probe_time = std::chrono::steady_clock::time_point{};
                update_wsl_state(*s, s->snapshot);
            }
        });
    }

    auto header_card = ktui::VStack {
        ktui::Text(page_title)
            .font_size(15.0f)
            .font_weight(ktui::FontWeight::SemiBold),
        ktui::Text(build_wsl_summary_text(state))
            .font_size(12.5f)
            .role(ktui::TextRole::Secondary)
            .bind(state.wsl_rev, [&state](ktui::RenderText& t, uint64_t) {
                t.set_text(build_wsl_summary_text(state));
            })
    }
    .spacing(4.0f)
    .align_items(ktui::AlignItems::FlexStart)
    .padding(12.0f, 8.0f, 12.0f, 8.0f);

    auto grid = ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
        .columns({
            ktui::DataGridColumn("名称").width(190.0f).sortable(true),
            ktui::DataGridColumn("发行版").width(135.0f).sortable(true),
            ktui::DataGridColumn("PID").width(72.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("用户").width(74.0f).sortable(true),
            ktui::DataGridColumn("CPU").width(78.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("内存 (RSS)").width(100.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("状态").width(84.0f).sortable(true),
            ktui::DataGridColumn("命令行").width(360.0f).sortable(true)
        })
        .row_height(density_row_height(state))
        .tabular_nums(true)
        .on_row_selected([&state](size_t idx) {
            if (idx < state.wsl_sorted_items.size()) {
                state.selected_wsl_pid.set(state.wsl_sorted_items[idx].pid);
            }
        })
        .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            int idx = -1;
            if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.wsl_sorted_items.size()) {
                idx = ev.vis_row;
                state.selected_wsl_pid.set(state.wsl_sorted_items[static_cast<size_t>(idx)].pid);
            }
            if (idx < 0 || static_cast<size_t>(idx) >= state.wsl_sorted_items.size()) return {};
            const auto p = state.wsl_sorted_items[static_cast<size_t>(idx)];
            const bool is_protected = (p.pid <= 1);
            const bool is_stopped = (p.state == 'T' || p.state == 't');
            const bool can_term_distro = (!p.distro.empty() && p.distro != "WSLg / System" && p.distro != "WSL2 System");

            return {
                ktui::MenuFlyoutItem("结束任务 (SIGTERM)")
                    .svg(menu_icons::kEndTask)
                    .disabled(is_protected)
                    .on_click([&state, pid = p.pid]() {
                        notify_status("结束 WSL 进程", state.wsl_manager.send_signal(pid, 15, false));
                    }),
                ktui::MenuFlyoutItem("强制结束 (SIGKILL)")
                    .svg(menu_icons::kEndTask)
                    .disabled(is_protected)
                    .on_click([&state, pid = p.pid]() {
                        notify_status("强制结束 WSL 进程", state.wsl_manager.send_signal(pid, 9, false));
                    }),
                ktui::MenuFlyoutItem("结束进程树")
                    .svg(menu_icons::kProcessTree)
                    .disabled(is_protected)
                    .on_click([&state, pid = p.pid]() {
                        notify_status("结束 WSL 进程树", state.wsl_manager.send_signal(pid, 15, true));
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem(is_stopped ? "恢复进程 (SIGCONT)" : "暂停进程 (SIGSTOP)")
                    .disabled(is_protected)
                    .on_click([&state, pid = p.pid, is_stopped]() {
                        notify_status(is_stopped ? "恢复 WSL 进程" : "暂停 WSL 进程",
                                      state.wsl_manager.send_signal(pid, is_stopped ? 18 : 19, false));
                    }),
                ktui::MenuFlyoutItem::separator(),
                ktui::MenuFlyoutItem("终止所属发行版")
                    .disabled(!can_term_distro)
                    .on_click([distro = p.distro]() {
                        notify_status("终止发行版", ktm::WslManager::terminate_distro(distro));
                    }),
                ktui::MenuFlyoutItem("复制命令行")
                    .svg(menu_icons::kCopy)
                    .on_click([cmd = p.cmdline]() {
                        copy_text_to_clipboard(cmd);
                    }),
                ktui::MenuFlyoutItem("复制 PID")
                    .svg(menu_icons::kCopy)
                    .on_click([pid = p.pid]() {
                        copy_text_to_clipboard(std::to_string(pid));
                    })
            };
        })
        .bind(state.wsl_rev, [&state, distro_name](ktui::RenderDataGrid& g, uint64_t) {
            update_wsl_grid_rows(state, g, distro_name);
        })
        .bind(state.search_query, [&state, distro_name](ktui::RenderDataGrid& g, const std::string&) {
            update_wsl_grid_rows(state, g, distro_name);
        });

    return ktui::VStack {
        std::move(header_card),
        ktui::Expanded { std::move(grid) }
    }
    .spacing(10.0f);
}

} // namespace ktm::ui
