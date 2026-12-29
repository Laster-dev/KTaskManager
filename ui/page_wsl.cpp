#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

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

std::string format_io_rate(double bps, int unit_idx) {
    if (bps < 1.0) return "0 MB/s";
    const double base = (unit_idx == 2) ? 1000.0 : 1024.0;
    char buf[48];
    if (bps >= base * base) {
        std::snprintf(buf, sizeof(buf), "%.1f %s", bps / (base * base), (unit_idx == 1) ? "MiB/s" : "MB/s");
    } else if (bps >= base) {
        std::snprintf(buf, sizeof(buf), "%.0f %s", bps / base, (unit_idx == 1) ? "KiB/s" : "KB/s");
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f B/s", bps);
    }
    return buf;
}

std::string format_linux_state(char st) {
    switch (st) {
        case 'R': return KTMT("Running");
        case 'S': return KTMT("Sleeping");
        case 'D': return KTMT("Disk sleep");
        case 'T':
        case 't': return KTMT("Stopped");
        case 'Z': return KTMT("Zombie");
        case 'I': return KTMT("Idle");
        default:  return std::string(1, st);
    }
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
            return "AF_HYPERV: " + s.error_message;
        }
        return KTMT("Connecting to WSL 2 kernel via AF_HYPERV...");
    }
    const int unit = state.byte_unit_idx.get();
    char cpu_buf[32];
    std::snprintf(cpu_buf, sizeof(cpu_buf), "%.1f%%", s.cpu_percent);
    std::string text = KTMT("AF_HYPERV connected");
    text += "  |  CPU: ";
    text += cpu_buf;
    text += " (" + std::to_string(s.ncpu) + ")  |  ";
    text += KTMT("VM Used");
    text += ": " + format_mem_size(s.mem_used_bytes, unit) + " / " + format_mem_size(s.mem_total_bytes, unit);
    text += "  |  ";
    text += KTMT("Page Cache");
    text += ": " + format_mem_size(s.mem_cache_bytes, unit);
    if (s.vmmem_working_set_bytes > 0) {
        text += "  |  ";
        text += KTMT("Host vmmem");
        text += ": " + format_mem_size(s.vmmem_working_set_bytes, unit);
    }
    return text;
}

ktui::DataGridRow make_wsl_grid_row(const ktm::WslProcessInfo* p, int unit, uint64_t max_mem, double max_io) {
    std::string display_name = p->comm;
    if (p->pid == 1) display_name += " [PID 1]";
    const double io_total = p->io_read_bps + p->io_write_bps;

    ktui::DataGridRow r({
        std::move(display_name),
        p->distro,
        std::to_string(p->pid),
        p->username.empty() ? std::to_string(p->uid) : p->username,
        std::to_string(p->threads),
        format_pct(p->cpu_percent),
        format_mem_size(p->rss_bytes, unit),
        format_io_rate(io_total, unit),
        format_linux_state(p->state),
        p->cmdline
    });
    r.id("wsl:" + std::to_string(p->pid));

    std::vector<ktui::DataGridCellMeta> metas(10);
    metas[5] = wsl_heat_cell(p->cpu_percent, 25.0);
    metas[6] = wsl_heat_cell(static_cast<double>(p->rss_bytes), static_cast<double>(max_mem));
    metas[7] = wsl_heat_cell(io_total, max_io);
    r.cell_meta(std::move(metas));
    return r;
}

void update_wsl_grid_rows(UiAppState& state, ktui::RenderDataGrid& grid, const std::string& filter_distro) {
    const auto& procs = state.wsl_snapshot.processes;
    const std::string q = lower_copy(state.search_query.get());

    std::vector<const ktm::WslProcessInfo*> list;
    list.reserve(procs.size());
    uint64_t max_mem = 1;
    double max_io = 1024.0;

    state.wsl_proc_by_pid.clear();
    state.wsl_proc_by_pid.reserve(procs.size());

    for (const auto& p : procs) {
        state.wsl_proc_by_pid[p.pid] = p;
        if (!filter_distro.empty() && p.distro != filter_distro) {
            continue;
        }
        if (!q.empty()) {
            const bool match =
                lower_copy(p.comm).find(q) != std::string::npos ||
                lower_copy(p.cmdline).find(q) != std::string::npos ||
                lower_copy(p.username).find(q) != std::string::npos ||
                lower_copy(p.distro).find(q) != std::string::npos ||
                std::to_string(p.pid).find(q) != std::string::npos;
            if (!match) continue;
        }
        if (p.rss_bytes > max_mem) max_mem = p.rss_bytes;
        const double io_tot = p.io_read_bps + p.io_write_bps;
        if (io_tot > max_io) max_io = io_tot;
        list.push_back(&p);
    }

    const int scol = grid.sorted_column();
    const auto sdir = grid.sort_direction();
    const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
    const int col = has_sort ? scol : state.wsl_sort_col;
    const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : (state.wsl_sort_dir != 0);

    auto compare_proc = [&](const ktm::WslProcessInfo* a, const ktm::WslProcessInfo* b) {
        int ord = 0;
        auto cmp_u64 = [](uint64_t x, uint64_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
        auto cmp_i64 = [](int64_t x, int64_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };
        auto cmp_str = [](const std::string& x, const std::string& y) {
            return ktm::win::compare_strings_native(x, y);
        };
        switch (col) {
            case 0: ord = cmp_str(a->comm, b->comm); break;
            case 1: ord = cmp_str(a->distro, b->distro); break;
            case 2: ord = cmp_u64(a->pid, b->pid); break;
            case 3: ord = cmp_str(a->username, b->username); break;
            case 4: ord = cmp_u64(a->threads, b->threads); break;
            case 5: ord = cmp_i64(static_cast<int64_t>(a->cpu_percent * 10.0 + 0.5),
                                  static_cast<int64_t>(b->cpu_percent * 10.0 + 0.5)); break;
            case 6: ord = cmp_u64(a->rss_bytes, b->rss_bytes); break;
            case 7: ord = cmp_u64(static_cast<uint64_t>((a->io_read_bps + a->io_write_bps) / 1024.0),
                                  static_cast<uint64_t>((b->io_read_bps + b->io_write_bps) / 1024.0)); break;
            case 8: ord = (a->state < b->state) ? -1 : ((a->state > b->state) ? 1 : 0); break;
            case 9: ord = cmp_str(a->cmdline, b->cmdline); break;
            default: break;
        }
        if (ord == 0) return a->pid < b->pid;
        return desc ? (ord > 0) : (ord < 0);
    };

    const int unit = state.byte_unit_idx.get();
    state.wsl_sorted_items.clear();
    state.wsl_visible_pids.clear();

    if (state.wsl_view_mode.get() == 1 && q.empty()) {
        // Tree view by ppid
        std::unordered_set<uint32_t> present;
        present.reserve(list.size());
        for (const auto* p : list) present.insert(p->pid);

        std::unordered_map<uint32_t, std::vector<const ktm::WslProcessInfo*>> children_map;
        std::vector<const ktm::WslProcessInfo*> roots;
        for (const auto* p : list) {
            if (p->ppid != 0 && p->ppid != p->pid && present.count(p->ppid)) {
                children_map[p->ppid].push_back(p);
            } else {
                roots.push_back(p);
            }
        }
        std::stable_sort(roots.begin(), roots.end(), compare_proc);
        for (auto& kv : children_map) {
            std::stable_sort(kv.second.begin(), kv.second.end(), compare_proc);
        }

        std::unordered_set<uint32_t> visited;
        visited.reserve(list.size());
        std::function<ktui::DataGridRow(const ktm::WslProcessInfo*, bool)> build_node =
            [&](const ktm::WslProcessInfo* p, bool parent_visible) -> ktui::DataGridRow {
            visited.insert(p->pid);
            ktui::DataGridRow r = make_wsl_grid_row(p, unit, max_mem, max_io);
            if (parent_visible) {
                state.wsl_visible_pids.push_back(p->pid);
            }
            auto it = children_map.find(p->pid);
            if (it != children_map.end() && !it->second.empty()) {
                const bool is_exp = (state.wsl_collapsed_pids.count(p->pid) == 0);
                r.is_expanded(is_exp);
                std::vector<ktui::DataGridRow> kids;
                kids.reserve(it->second.size());
                for (const auto* ch : it->second) {
                    if (visited.count(ch->pid)) continue;
                    kids.push_back(build_node(ch, parent_visible && is_exp));
                }
                if (!kids.empty()) {
                    r.children(std::move(kids));
                }
            }
            return r;
        };

        std::vector<ktui::DataGridRow> rows;
        rows.reserve(roots.size());
        for (const auto* root : roots) {
            if (visited.count(root->pid)) continue;
            rows.push_back(build_node(root, true));
        }
        grid.set_tree_rows(std::move(rows));
        return;
    }

    // Flat list view
    std::stable_sort(list.begin(), list.end(), compare_proc);
    state.wsl_sorted_items.reserve(list.size());
    state.wsl_visible_pids.reserve(list.size());

    std::vector<ktui::DataGridRow> rows;
    rows.reserve(list.size());
    for (const auto* p : list) {
        state.wsl_sorted_items.push_back(*p);
        state.wsl_visible_pids.push_back(p->pid);
        rows.push_back(make_wsl_grid_row(p, unit, max_mem, max_io));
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
#if !defined(_WIN32)
    (void)state;
    (void)snap;
    return;
#else
    uint64_t vmmem_ws = 0;
    bool has_vmmem = false;
    if (snap && state.update_speed_idx.get() != 3) {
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
        state.wsl_manager.try_disconnect();
    }

    // Fast path when on WSL page & elevated: collect AF_HYPERV directly (~1-2ms) without waiting on wsl.exe
    if (on_wsl_page && ktm::SystemController::is_elevated() &&
        !state.wsl_probe_inflight.exchange(true, std::memory_order_acq_rel)) {
        const bool need_full_probe =
            (state.wsl_last_probe_time.time_since_epoch().count() == 0 ||
             (now - state.wsl_last_probe_time) >= std::chrono::milliseconds(2500));
        if (need_full_probe) {
            state.wsl_last_probe_time = now;
        }
        auto weak_st = state.weak_from_this();
        auto cached_distros = state.wsl_distros;
        std::thread([weak_st, has_vmmem, vmmem_ws, need_full_probe, cached_distros = std::move(cached_distros)]() mutable {
            ktm::WslProbeResult probe;
            if (need_full_probe) {
                probe = ktm::WslManager::probe_wsl2_status(has_vmmem);
            } else {
                probe.has_wsl2_installed = true;
                probe.wsl2_running = true;
                probe.distros = std::move(cached_distros);
            }
            ktm::WslSnapshot snap_wsl;
            if (auto st = weak_st.lock()) {
                if (probe.wsl2_running || has_vmmem) {
                    snap_wsl = st->wsl_manager.collect_snapshot(vmmem_ws, probe.distros);
                } else {
                    snap_wsl.wsl2_running = false;
                    snap_wsl.distros = probe.distros;
                }
            }
            if (auto st = weak_st.lock()) {
                const bool posted = st->post_to_ui([weak_st, need_full_probe, probe = std::move(probe),
                                                    snap_wsl = std::move(snap_wsl)]() mutable {
                    auto s = weak_st.lock();
                    if (!s) return;
                    s->wsl_probe_inflight.store(false, std::memory_order_release);
                    if (need_full_probe) {
                        const std::string old_sig = running_distro_signature(s->wsl_distros);
                        const std::string new_sig = running_distro_signature(probe.distros);
                        s->wsl_distros = std::move(probe.distros);
                        const auto tnow = std::chrono::steady_clock::now();
                        if (probe.wsl2_running) {
                            s->wsl_has_zero_since = false;
                            if (!s->wsl_nav_visible.get()) s->wsl_nav_visible.set(true);
                            else if (old_sig != new_sig) s->wsl_menu_rev.set(s->wsl_menu_rev.get() + 1);
                        } else if (s->wsl_nav_visible.get()) {
                            if (!s->wsl_has_zero_since) {
                                s->wsl_has_zero_since = true;
                                s->wsl_zero_since = tnow;
                            } else if ((tnow - s->wsl_zero_since) >= std::chrono::milliseconds(2500)) {
                                s->wsl_has_zero_since = false;
                                s->wsl_nav_visible.set(false);
                                s->wsl_manager.try_disconnect();
                            }
                        }
                    }
                    s->wsl_snapshot = std::move(snap_wsl);
                    s->wsl_rev.set(s->wsl_rev.get() + 1);
                });
                if (!posted) {
                    st->wsl_probe_inflight.store(false, std::memory_order_release);
                }
            }
        }).detach();
        return;
    }

    const auto probe_interval = std::chrono::milliseconds(2000);
    if ((state.wsl_last_probe_time.time_since_epoch().count() == 0 ||
         (now - state.wsl_last_probe_time) >= probe_interval) &&
        !state.wsl_probe_inflight.exchange(true, std::memory_order_acq_rel)) {
        state.wsl_last_probe_time = now;

        auto weak_st = state.weak_from_this();
        const bool elevated = ktm::SystemController::is_elevated();

        std::thread([weak_st, has_vmmem, on_wsl_page, elevated]() {
            auto probe = ktm::WslManager::probe_wsl2_status(has_vmmem);
            const bool should_prewarm = (elevated && probe.wsl2_running && !on_wsl_page);

            if (auto st = weak_st.lock()) {
                const bool posted = st->post_to_ui([weak_st, probe = std::move(probe), should_prewarm]() mutable {
                    auto s = weak_st.lock();
                    if (!s) return;
                    s->wsl_probe_inflight.store(false, std::memory_order_release);

                    const bool was_visible = s->wsl_nav_visible.get();
                    const std::string old_sig = running_distro_signature(s->wsl_distros);
                    const std::string new_sig = running_distro_signature(probe.distros);
                    s->wsl_distros = std::move(probe.distros);

                    const auto tnow = std::chrono::steady_clock::now();
                    if (probe.wsl2_running) {
                        s->wsl_has_zero_since = false;
                        if (!was_visible) {
                            s->wsl_nav_visible.set(true);
                        } else if (old_sig != new_sig) {
                            s->wsl_menu_rev.set(s->wsl_menu_rev.get() + 1);
                        }
                        if (should_prewarm && !was_visible) {
                            auto w2 = s->weak_from_this();
                            std::thread([w2]() {
                                if (auto st2 = w2.lock()) st2->wsl_manager.prewarm();
                            }).detach();
                        }
                    } else {
                        if (was_visible) {
                            if (!s->wsl_has_zero_since) {
                                s->wsl_has_zero_since = true;
                                s->wsl_zero_since = tnow;
                            } else if ((tnow - s->wsl_zero_since) >= std::chrono::milliseconds(2500)) {
                                s->wsl_has_zero_since = false;
                                s->wsl_nav_visible.set(false);
                                s->wsl_manager.try_disconnect();
                            }
                        }
                    }
                });
                if (!posted) {
                    st->wsl_probe_inflight.store(false, std::memory_order_release);
                }
            }
        }).detach();
    }
#endif
}

ktui::WidgetPtr build_wsl_page(UiAppState& state, const std::string& distro_name) {
    const bool elevated = ktm::SystemController::is_elevated();
    const std::string page_title = distro_name.empty() ? "WSL 2" : (distro_name + " (WSL 2)");

    if (!elevated) {
        return ktui::VStack {
            ktui::SettingsCard(page_title + " — " + KTMT("Administrator elevation required"))
                .description(KTMT("KTaskManager connects directly to the WSL 2 kernel over Hyper-V Socket (AF_HYPERV) with zero polling overhead. This system channel requires running as Administrator."))
                .child(
                    ktui::Button(KTMT("Restart as Administrator"))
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

    if (state.app) {
        auto weak_st = state.weak_from_this();
        state.app->dispatcher().post_task([weak_st]() {
            if (auto s = weak_st.lock()) {
                uint64_t vmmem_ws = 0;
                if (s->snapshot) {
                    for (const auto& p : s->snapshot->processes) {
                        const std::string ln = lower_copy(p.name);
                        if (ln == "vmmem" || ln == "vmmem.exe" || ln == "vmmemwsl" || ln == "vmmemwsl.exe") {
                            vmmem_ws += p.working_set_bytes;
                        }
                    }
                }
                auto distros_copy = s->wsl_distros;
#if defined(_WIN32)
                std::thread([weak_st, vmmem_ws, distros_copy = std::move(distros_copy)]() mutable {
                    if (auto st = weak_st.lock()) {
                        auto snap_wsl = st->wsl_manager.collect_snapshot(vmmem_ws, distros_copy);
                        st->post_to_ui([weak_st, snap_wsl = std::move(snap_wsl)]() mutable {
                            if (auto s2 = weak_st.lock()) {
                                s2->wsl_snapshot = std::move(snap_wsl);
                                s2->wsl_rev.set(s2->wsl_rev.get() + 1);
                            }
                        });
                    }
                }).detach();
#else
                (void)distros_copy;
#endif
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
            ktui::DataGridColumn(KTMT("Name")).width(200.0f).sortable(true),
            ktui::DataGridColumn(KTMT("Distro")).width(120.0f).sortable(true),
            ktui::DataGridColumn("PID").width(68.0f).sortable(true).numeric(true),
            ktui::DataGridColumn(KTMT("User")).width(105.0f).sortable(true),
            ktui::DataGridColumn(KTMT("Threads")).width(68.0f).sortable(true).numeric(true),
            ktui::DataGridColumn("CPU").width(76.0f).sortable(true).numeric(true),
            ktui::DataGridColumn(KTMT("Memory (RSS)")).width(100.0f).sortable(true).numeric(true),
            ktui::DataGridColumn(KTMT("Disk I/O")).width(98.0f).sortable(true).numeric(true),
            ktui::DataGridColumn(KTMT("Status")).width(86.0f).sortable(true),
            ktui::DataGridColumn(KTMT("Command line")).width(360.0f).sortable(true)
        })
        .row_height(density_row_height(state))
        .tabular_nums(true)
        .on_row_selected([&state](size_t idx) {
            if (idx < state.wsl_visible_pids.size()) {
                state.selected_wsl_pid.set(state.wsl_visible_pids[idx]);
            }
        })
        .on_row_expanded([&state](const std::string& row_id, bool expanded) {
            if (row_id.rfind("wsl:", 0) != 0) return;
            const uint32_t pid = static_cast<uint32_t>(std::strtoul(row_id.c_str() + 4, nullptr, 10));
            if (pid == 0) return;
            if (expanded) state.wsl_collapsed_pids.erase(pid);
            else state.wsl_collapsed_pids.insert(pid);
        })
        .context_menu_builder([&state, distro_name](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
            uint32_t pid = 0;
            bool resolved = false;
            if (ev.grid && ev.orig_row >= 0 &&
                static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                if (rid.rfind("wsl:", 0) == 0) {
                    pid = static_cast<uint32_t>(std::strtoul(rid.c_str() + 4, nullptr, 10));
                    resolved = true;
                }
            }
            if (!resolved && ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.wsl_visible_pids.size()) {
                pid = state.wsl_visible_pids[static_cast<size_t>(ev.vis_row)];
                resolved = true;
            }
            if (resolved) {
                state.selected_wsl_pid.set(pid);
            } else {
                pid = state.selected_wsl_pid.get();
            }

            auto it = state.wsl_proc_by_pid.find(pid);
            const bool has_proc = (it != state.wsl_proc_by_pid.end());
            const ktm::WslProcessInfo p = has_proc ? it->second : ktm::WslProcessInfo{};
            const bool is_protected = (!has_proc || p.pid <= 1);
            const bool is_stopped = (p.state == 'T' || p.state == 't');
            const std::string target_distro = !distro_name.empty() ? distro_name
                : ((!p.distro.empty() && p.distro != "WSLg / System" && p.distro != "WSL2 System") ? p.distro : "");
            const int cur_view = state.wsl_view_mode.get();

            std::vector<ktui::MenuFlyoutItem> items;
            if (has_proc) {
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT("End task"))
                        .svg(menu_icons::kEndTask)
                        .disabled(is_protected)
                        .on_click([&state, pid = p.pid]() {
                            notify_status(KTMT("End WSL process"), state.wsl_manager.send_signal(pid, 15, false));
                        }));
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT("Force kill (SIGKILL)"))
                        .svg(menu_icons::kEndTask)
                        .disabled(is_protected)
                        .on_click([&state, pid = p.pid]() {
                            notify_status(KTMT("Force kill (SIGKILL)"), state.wsl_manager.send_signal(pid, 9, false));
                        }));
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT("End process tree"))
                        .svg(menu_icons::kProcessTree)
                        .disabled(is_protected)
                        .on_click([&state, pid = p.pid]() {
                            notify_status(KTMT("End process tree"), state.wsl_manager.send_signal(pid, 15, true));
                        }));
                items.push_back(ktui::MenuFlyoutItem::separator());
                items.push_back(
                    ktui::MenuFlyoutItem(is_stopped ? KTMT("Resume process (SIGCONT)") : KTMT("Pause process (SIGSTOP)"))
                        .disabled(is_protected)
                        .on_click([&state, pid = p.pid, is_stopped]() {
                            notify_status(is_stopped ? KTMT("Resume process (SIGCONT)") : KTMT("Pause process (SIGSTOP)"),
                                          state.wsl_manager.send_signal(pid, is_stopped ? 18 : 19, false));
                        }));
                items.push_back(ktui::MenuFlyoutItem::separator());
            }

            items.push_back(
                ktui::MenuFlyoutItem(KTMT("View mode"))
                    .svg(menu_icons::kViewMode)
                    .sub_items({
                        ktui::MenuFlyoutItem(KTMT("Flat list view"))
                            .radio(true)
                            .checked(cur_view == 0)
                            .on_click([&state]() {
                                state.wsl_view_mode.set(0);
                            }),
                        ktui::MenuFlyoutItem(KTMT("Process tree view"))
                            .radio(true)
                            .checked(cur_view == 1)
                            .on_click([&state]() {
                                state.wsl_view_mode.set(1);
                            })
                    }));
            items.push_back(ktui::MenuFlyoutItem::separator());
            items.push_back(
                ktui::MenuFlyoutItem(KTMT("Open terminal"))
                    .on_click([target_distro]() {
                        notify_status(KTMT("Open terminal"), ktm::WslManager::open_distro_terminal(target_distro));
                    }));
            items.push_back(
                ktui::MenuFlyoutItem(KTMT("Drop WSL page cache"))
                    .on_click([&state]() {
                        notify_status(KTMT("Drop WSL page cache"), state.wsl_manager.drop_caches());
                    }));
            items.push_back(
                ktui::MenuFlyoutItem(KTMT("Terminate distro"))
                    .disabled(target_distro.empty())
                    .on_click([target_distro]() {
                        notify_status(KTMT("Terminate distro"), ktm::WslManager::terminate_distro(target_distro));
                    }));
            items.push_back(
                ktui::MenuFlyoutItem(KTMT("Shutdown all WSL"))
                    .on_click([&state]() {
                        notify_status(KTMT("Shutdown all WSL"), ktm::WslManager::shutdown_all());
                        state.wsl_manager.disconnect();
                    }));

            if (has_proc) {
                items.push_back(ktui::MenuFlyoutItem::separator());
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT("Copy command line"))
                        .svg(menu_icons::kCopy)
                        .on_click([cmd = p.cmdline]() {
                            copy_text_to_clipboard(cmd);
                        }));
                items.push_back(
                    ktui::MenuFlyoutItem(KTMT("Copy PID"))
                        .svg(menu_icons::kCopy)
                        .on_click([pid = p.pid]() {
                            copy_text_to_clipboard(std::to_string(pid));
                        }));
            }
            return items;
        })
        .bind(state.wsl_rev, [&state, distro_name](ktui::RenderDataGrid& g, uint64_t) {
            update_wsl_grid_rows(state, g, distro_name);
        })
        .bind(state.wsl_view_mode, [&state, distro_name](ktui::RenderDataGrid& g, int) {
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
