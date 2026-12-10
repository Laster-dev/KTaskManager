#include "ui_state.hpp"
#include "context_menu_kit.hpp"

#include <algorithm>
#include <cstdio>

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

ktui::WidgetPtr build_connections_page(UiAppState& state) {
    auto update_rows = [&state](ktui::RenderDataGrid& grid) {
        if (!state.snapshot) return;
        const auto& conns = state.snapshot->connections;

        const std::string q = lower_copy(state.search_query.get());
        std::vector<const ktm::NetworkConnectionInfo*> list;
        list.reserve(conns.size());
        for (const auto& c : conns) {
            if (!q.empty()) {
                bool match = lower_copy(c.process_name).find(q) != std::string::npos ||
                             lower_copy(c.protocol).find(q) != std::string::npos ||
                             lower_copy(c.local_addr).find(q) != std::string::npos ||
                             lower_copy(c.remote_addr).find(q) != std::string::npos ||
                             lower_copy(c.state).find(q) != std::string::npos ||
                             std::to_string(c.pid).find(q) != std::string::npos ||
                             std::to_string(c.local_port).find(q) != std::string::npos ||
                             std::to_string(c.remote_port).find(q) != std::string::npos;
                if (!match) continue;
            }
            list.push_back(&c);
        }

        const int scol = grid.sorted_column();
        const auto sdir = grid.sort_direction();
        const bool has_sort = (scol >= 0 && sdir != ktui::DataGridSortDirection::None);
        const int col = has_sort ? scol : 0;
        const bool desc = has_sort ? (sdir == ktui::DataGridSortDirection::Descending) : false;

        std::stable_sort(list.begin(), list.end(), [&](const ktm::NetworkConnectionInfo* a, const ktm::NetworkConnectionInfo* b) {
            int ord = 0;
            auto cmp_str = [](const std::string& x, const std::string& y) {
                auto lx = lower_copy(x), ly = lower_copy(y);
                return (lx < ly) ? -1 : ((lx > ly) ? 1 : 0);
            };
            auto cmp_u32 = [](uint32_t x, uint32_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };

            switch (col) {
                case 0: ord = cmp_str(a->process_name, b->process_name); break;
                case 1: ord = cmp_u32(a->pid, b->pid); break;
                case 2: ord = cmp_str(a->protocol, b->protocol); break;
                case 3: ord = cmp_str(a->local_addr, b->local_addr); break;
                case 4: ord = cmp_u32(a->local_port, b->local_port); break;
                case 5: ord = cmp_str(a->remote_addr, b->remote_addr); break;
                case 6: ord = cmp_u32(a->remote_port, b->remote_port); break;
                case 7: ord = cmp_str(a->state, b->state); break;
                default: break;
            }
            if (ord == 0) ord = cmp_u32(a->local_port, b->local_port);
            return desc ? (ord > 0) : (ord < 0);
        });

        state.conn_sorted_items.clear();
        state.conn_sorted_items.reserve(list.size());
        state.conn_row_icons->clear();

        std::vector<ktui::DataGridRow> rows;
        rows.reserve(list.size());
        for (size_t i = 0; i < list.size(); ++i) {
            const auto* c = list[i];
            state.conn_sorted_items.push_back(*c);
            std::string rid = "cn:" + c->protocol + ":" + c->local_addr + ":" + std::to_string(c->local_port) +
                              ":" + c->remote_addr + ":" + std::to_string(c->remote_port) + ":" + std::to_string(c->pid);
            (*state.conn_row_icons)[rid] = resolve_row_icon(state.engine.icon_cache(), c->process_image_path);

            ktui::DataGridRow r({
                c->process_name,
                std::to_string(c->pid),
                c->protocol,
                c->local_addr,
                std::to_string(c->local_port),
                c->remote_addr,
                c->remote_port > 0 ? std::to_string(c->remote_port) : "*",
                c->state
            });
            r.id(std::move(rid));
            r.icon_svg("M0 0");
            rows.push_back(std::move(r));
        }

        grid.set_tree_rows(std::move(rows));
    };

    return ktui::DataGrid()
        .multi_select(false)
        .reserve_scrollbar_space(true)
            .columns({
                ktui::DataGridColumn(KTMT("Processes")).width(200.0f).sortable(true),
                ktui::DataGridColumn("PID").width(68.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Protocol")).width(68.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Local address")).width(160.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Local port")).width(82.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Remote address")).width(160.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Remote port")).width(82.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Status")).width(116.0f).sortable(true)
            })
            .row_height(density_row_height(state))
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.conn_row_icons))
            .on_row_selected([&state](size_t idx) {
                state.selected_conn_idx.set(static_cast<int>(idx));
            })
            .context_menu_builder([&state](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                int idx = state.selected_conn_idx.get();
                if (ev.vis_row >= 0 && static_cast<size_t>(ev.vis_row) < state.conn_sorted_items.size()) {
                    idx = ev.vis_row;
                    state.selected_conn_idx.set(idx);
                }
                if (idx < 0 || static_cast<size_t>(idx) >= state.conn_sorted_items.size()) return {};
                const auto c = state.conn_sorted_items[static_cast<size_t>(idx)];
                const bool can_close = (c.protocol == "TCP" && c.state == "ESTABLISHED");
                std::string endpoint_str = c.local_addr + ":" + std::to_string(c.local_port) +
                                           " -> " + c.remote_addr + ":" + std::to_string(c.remote_port);

                return {
                    ktui::MenuFlyoutItem(KTMT("Disconnect"))
                        .svg(menu_icons::kDisconnect)
                        .disabled(!can_close)
                        .on_click([c]() {
                            auto st = ktm::ConnectionCollector::close_tcp_connection(
                                c.local_addr_v4, c.local_port, c.remote_addr_v4, c.remote_port);
                            notify_status(KTMT("Disconnect TCP connection"), st);
                        }),
                    ktui::MenuFlyoutItem(KTMT("End task"))
                        .svg(menu_icons::kEndTask)
                        .disabled(c.pid <= 4)
                        .on_click([pid = c.pid]() {
                            notify_status(KTMT("End task"), ktm::ProcessController::terminate_process(pid));
                        }),
                    ktui::MenuFlyoutItem::separator(),
                    ktui::MenuFlyoutItem(KTMT("Copy endpoint"))
                        .svg(menu_icons::kCopy)
                        .on_click([endpoint_str]() {
                            copy_text_to_clipboard(endpoint_str);
                        }),
                    ktui::MenuFlyoutItem(KTMT("Process inspector (deep details)"))
                        .svg(menu_icons::kInspector)
                        .disabled(c.pid == 0)
                        .on_click([&state, pid = c.pid]() {
                            show_process_inspector_dialog(state, pid);
                        }),
                    ktui::MenuFlyoutItem(KTMT("Go to details"))
                        .svg(menu_icons::kGoTo)
                        .disabled(c.pid == 0)
                        .on_click([&state, pid = c.pid]() {
                            state.selected_detail_pid.set(pid);
                            state.pending_select_detail_pid = pid;
                            state.nav_selected.set("details");
                        })
                };
            })
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) { update_rows(g); })
            .bind(state.search_query, [update_rows](ktui::RenderDataGrid& g, const std::string&) { update_rows(g); });
}

} // namespace ktm::ui
