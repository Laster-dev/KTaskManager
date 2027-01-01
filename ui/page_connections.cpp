#include "ui_state.hpp"
#include "context_menu_kit.hpp"
#include "ktm/proxy_topology.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

std::string direction_label(ktm::ConnectionDirection dir) {
    switch (dir) {
        case ktm::ConnectionDirection::Listening: return KTMT("Listening");
        case ktm::ConnectionDirection::Outbound:  return KTMT("Outbound");
        case ktm::ConnectionDirection::Loopback:  return KTMT("Loopback");
    }
    return "";
}

ktui::Color hex_rgb(uint32_t rgb, float a = 1.0f) noexcept {
    return ktui::Color{
        static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(rgb & 0xFFu) / 255.0f,
        a
    };
}

std::string truncate_label(const std::string& s, float max_px, float font_size) {
    if (s.empty() || max_px <= 12.0f) return "";
    if (ktui::TextMeasure::measure(s, font_size).x <= max_px) return s;
    std::string out = s;
    while (out.size() > 3) {
        out.pop_back();
        // Avoid splitting multi-byte UTF-8 continuation bytes
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0u) == 0x80u) {
            out.pop_back();
        }
        std::string cand = out + "...";
        if (ktui::TextMeasure::measure(cand, font_size).x <= max_px) return cand;
    }
    return "...";
}

void draw_cubic_bezier(ktui::PaintContext& ctx,
                       ktui::PointF p0, ktui::PointF p1,
                       ktui::PointF p2, ktui::PointF p3,
                       ktui::Color col, float width) {
    constexpr int kSegs = 14;
    ktui::PointF prev = p0;
    for (int i = 1; i <= kSegs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSegs);
        const float u = 1.0f - t;
        const float b0 = u * u * u;
        const float b1 = 3.0f * u * u * t;
        const float b2 = 3.0f * u * t * t;
        const float b3 = t * t * t;
        ktui::PointF cur{
            b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x,
            b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y
        };
        ctx.draw_line(prev, cur, col, width);
        prev = cur;
    }
    // Compact arrowhead at p3 pointing along tangent (p3 - p2)
    float dx = p3.x - p2.x;
    float dy = p3.y - p2.y;
    const float len = std::hypot(dx, dy);
    if (len > 1e-3f) {
        dx /= len;
        dy /= len;
        constexpr float kHead = 5.5f;
        const float px = -dy;
        const float py = dx;
        ktui::PointF a{p3.x - dx * kHead + px * (kHead * 0.55f), p3.y - dy * kHead + py * (kHead * 0.55f)};
        ktui::PointF b{p3.x - dx * kHead - px * (kHead * 0.55f), p3.y - dy * kHead - py * (kHead * 0.55f)};
        ctx.draw_line(a, p3, col, width);
        ctx.draw_line(b, p3, col, width);
    }
}

struct TopoCardHit {
    std::string node_id;
    uint32_t pid = 0;
    ktui::Rect rect{};
    int tier = 0; // 0=client, 1=proxy, 2=upstream
};

struct TopologyViewState {
    ktm::ProxyTopologyGraph graph;
    uint64_t built_rev = 0;
    bool frozen = false;
    std::string hovered_id;
    std::vector<TopoCardHit> hits;
    ktui::State<bool> frozen_state{false};
    ktui::State<uint64_t> topo_rev{0};
};

void rebuild_topology_if_needed(UiAppState& state, TopologyViewState& topo, bool force = false) {
    if (topo.frozen && !force) return;
    if (!state.snapshot) return;
    const uint64_t cur_rev = state.rev.get();
    if (!force && topo.built_rev == cur_rev && cur_rev != 0) return;
    topo.built_rev = cur_rev;
    auto sys_proxy = ktm::query_system_proxy();
    topo.graph = ktm::build_proxy_topology(state.snapshot->connections, sys_proxy);
}

void paint_proxy_topology(ktui::PaintContext& ctx, ktui::Vec2 sz, TopologyViewState& topo) {
    if (sz.x < 40.0f || sz.y < 40.0f) return;

    const auto& theme = ktui::ThemeContext::current();
    const bool is_dark = theme.is_dark;
    const ktui::Rect bounds = ktui::Rect::from_xywh(0.0f, 0.0f, sz.x, sz.y);

    const ktui::Color bg = is_dark ? ktui::Color{0.09f, 0.10f, 0.12f, 1.0f}
                                   : ktui::Color{0.97f, 0.98f, 0.99f, 1.0f};
    const ktui::Color border = is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.08f}
                                       : ktui::Color{0.0f, 0.0f, 0.0f, 0.08f};
    const ktui::Color txt_pri = theme.colors.text_primary;
    const ktui::Color txt_sec = theme.colors.text_secondary;

    ctx.draw_box(bounds, bg, border, 8.0f, 1.0f);
    ctx.push_clip(ktui::Rect::from_xywh(1.0f, 1.0f, sz.x - 2.0f, sz.y - 2.0f), 7.0f);

    topo.hits.clear();

    const auto& g = topo.graph;
    if (g.proxies.empty()) {
        const std::string empty_title = KTMT("No local proxy chains detected");
        std::string empty_sub = KTMT("System proxy") + std::string(": ");
        empty_sub += (g.system_proxy.enabled && !g.system_proxy.raw_server.empty())
            ? g.system_proxy.raw_server
            : KTMT("Off");
        const float tw = ktui::TextMeasure::measure(empty_title, 14.0f).x;
        const float sw = ktui::TextMeasure::measure(empty_sub, 12.0f).x;
        ctx.draw_text(empty_title, ktui::PointF{(sz.x - tw) * 0.5f, sz.y * 0.5f - 18.0f},
                      14.0f, txt_pri, ktui::FontWeight::SemiBold);
        ctx.draw_text(empty_sub, ktui::PointF{(sz.x - sw) * 0.5f, sz.y * 0.5f + 6.0f},
                      12.0f, txt_sec);
        ctx.pop_clip();
        return;
    }

    // Hard visual caps to guarantee < 0.2ms GPU draw time even under heavy connection load
    constexpr size_t kMaxClients = 14;
    constexpr size_t kMaxProxies = 8;
    constexpr size_t kMaxUpstreams = 14;

    const size_t shown_clients = std::min(g.clients.size(), kMaxClients);
    const size_t shown_proxies = std::min(g.proxies.size(), kMaxProxies);
    const size_t shown_upstreams = std::min(g.upstreams.size(), kMaxUpstreams);
    const size_t extra_clients = g.clients.size() - shown_clients;
    const size_t extra_proxies = g.proxies.size() - shown_proxies;
    const size_t extra_upstreams = g.upstreams.size() - shown_upstreams;

    const float pad_x = 18.0f;
    const float header_y = 12.0f;
    const float content_top = 38.0f;
    const float content_h = std::max(80.0f, sz.y - content_top - 14.0f);
    const float usable_w = std::max(240.0f, sz.x - pad_x * 2.0f);
    const float col_w = std::clamp(usable_w * 0.27f, 140.0f, 260.0f);
    const float gap_x = std::max(28.0f, (usable_w - col_w * 3.0f) * 0.5f);

    const float col_x[3] = {
        pad_x,
        pad_x + col_w + gap_x,
        pad_x + (col_w + gap_x) * 2.0f
    };

    // Column headers
    const char* col_titles[3] = {
        KTMT("Client apps"),
        KTMT("Local proxies"),
        KTMT("Upstream servers")
    };
    const uint32_t tier_accents[3] = {0x0078D4, 0x8764B8, 0x10893E};
    for (int t = 0; t < 3; ++t) {
        ctx.draw_rect(ktui::Rect::from_xywh(col_x[t], header_y + 4.0f, 8.0f, 8.0f),
                      hex_rgb(tier_accents[t], 0.95f), 4.0f, 0.0f);
        ctx.draw_text(col_titles[t], ktui::PointF{col_x[t] + 14.0f, header_y},
                      12.0f, txt_sec, ktui::FontWeight::SemiBold);
    }

    // Build card layout helper
    struct CardVisual {
        std::string id;
        uint32_t pid = 0;
        std::string title;
        std::string subtitle;
        std::string badge;
        uint32_t accent = 0x0078D4;
        int tier = 0;
        ktui::Rect rect{};
    };
    std::vector<CardVisual> cards;
    cards.reserve(shown_clients + shown_proxies + shown_upstreams + 3);
    std::unordered_map<std::string, ktui::Rect> rect_by_id;

    auto layout_column = [&](int tier, size_t count, bool has_extra, auto&& fill_card) {
        const size_t total_slots = count + (has_extra ? 1 : 0);
        if (total_slots == 0) return;
        const float gap_y = 8.0f;
        const float max_card_h = (tier == 1) ? 56.0f : 44.0f;
        const float min_card_h = 28.0f;
        float card_h = std::clamp(
            (content_h - gap_y * static_cast<float>(total_slots > 1 ? total_slots - 1 : 0)) /
                static_cast<float>(total_slots),
            min_card_h, max_card_h);
        const float total_h = card_h * static_cast<float>(total_slots) +
                              gap_y * static_cast<float>(total_slots > 1 ? total_slots - 1 : 0);
        float y = content_top + std::max(0.0f, (content_h - total_h) * 0.5f);

        for (size_t i = 0; i < total_slots; ++i) {
            CardVisual cv;
            cv.tier = tier;
            cv.accent = tier_accents[tier];
            cv.rect = ktui::Rect::from_xywh(col_x[tier], y, col_w, card_h);
            fill_card(i, i == count, cv);
            rect_by_id[cv.id] = cv.rect;
            if (!cv.id.empty() && cv.id.rfind("more:", 0) != 0) {
                topo.hits.push_back(TopoCardHit{cv.id, cv.pid, cv.rect, tier});
            }
            cards.push_back(std::move(cv));
            y += card_h + gap_y;
        }
    };

    layout_column(0, shown_clients, extra_clients > 0, [&](size_t i, bool is_more, CardVisual& cv) {
        if (is_more) {
            cv.id = "more:c";
            cv.title = "+" + std::to_string(extra_clients) + " more";
            return;
        }
        const auto& c = g.clients[i];
        cv.id = "c:" + std::to_string(c.pid);
        cv.pid = c.pid;
        cv.title = c.process_name;
        cv.subtitle = "PID " + std::to_string(c.pid);
        cv.badge = std::to_string(c.total_connections);
    });

    layout_column(1, shown_proxies, extra_proxies > 0, [&](size_t i, bool is_more, CardVisual& cv) {
        if (is_more) {
            cv.id = "more:p";
            cv.title = "+" + std::to_string(extra_proxies) + " more";
            return;
        }
        const auto& p = g.proxies[i];
        cv.id = "p:" + std::to_string(p.pid);
        cv.pid = p.pid;
        cv.title = p.process_name;
        std::string ports;
        for (size_t k = 0; k < p.listen_ports.size() && k < 3; ++k) {
            if (k > 0) ports += ", ";
            ports += ":" + std::to_string(p.listen_ports[k]);
        }
        if (p.listen_ports.size() > 3) ports += "...";
        cv.subtitle = "PID " + std::to_string(p.pid) + (ports.empty() ? "" : ("  " + ports));
        cv.badge = p.is_system_proxy ? KTMT("System proxy")
                                     : (std::to_string(p.inbound_connections) + "/" + std::to_string(p.outbound_connections));
        if (p.is_system_proxy) cv.accent = 0xE3008C;
    });

    layout_column(2, shown_upstreams, extra_upstreams > 0, [&](size_t i, bool is_more, CardVisual& cv) {
        if (is_more) {
            cv.id = "more:u";
            cv.title = "+" + std::to_string(extra_upstreams) + " more";
            return;
        }
        const auto& u = g.upstreams[i];
        cv.id = "u:" + u.endpoint;
        cv.title = u.remote_addr;
        cv.subtitle = ":" + std::to_string(u.remote_port);
        cv.badge = std::to_string(u.total_connections);
    });

    // Determine highlighted node set when hovering
    std::unordered_set<std::string> hi_nodes;
    const bool has_hover = !topo.hovered_id.empty() && rect_by_id.count(topo.hovered_id) > 0;
    if (has_hover) {
        hi_nodes.insert(topo.hovered_id);
        for (const auto& e : g.edges) {
            if (e.from_id == topo.hovered_id) hi_nodes.insert(e.to_id);
            if (e.to_id == topo.hovered_id) hi_nodes.insert(e.from_id);
        }
    }

    // 1. Draw Bezier edges first (behind cards)
    const bool show_all_edge_pills = (g.edges.size() <= 14);
    for (const auto& e : g.edges) {
        auto it_from = rect_by_id.find(e.from_id);
        auto it_to = rect_by_id.find(e.to_id);
        if (it_from == rect_by_id.end() || it_to == rect_by_id.end()) continue;

        const bool edge_hi = !has_hover ||
            (e.from_id == topo.hovered_id || e.to_id == topo.hovered_id);
        const float alpha = edge_hi ? (has_hover ? 0.92f : 0.62f) : 0.14f;
        const float line_w = edge_hi ? (has_hover ? 2.1f : 1.5f) : 1.0f;
        const uint32_t edge_rgb = (e.kind == ktm::ProxyEdgeKind::ClientToProxy)
            ? 0x0078D4
            : ((e.kind == ktm::ProxyEdgeKind::ProxyToProxy) ? 0x8764B8 : 0x10893E);
        const ktui::Color col = hex_rgb(edge_rgb, alpha);

        ktui::PointF p0, p1, p2, p3;
        if (e.kind == ktm::ProxyEdgeKind::ProxyToProxy) {
            // Curved loop on the right edge of the proxy column
            p0 = ktui::PointF{it_from->second.max_x, (it_from->second.min_y + it_from->second.max_y) * 0.5f};
            p3 = ktui::PointF{it_to->second.max_x, (it_to->second.min_y + it_to->second.max_y) * 0.5f};
            const float bulge = 26.0f;
            p1 = ktui::PointF{p0.x + bulge, p0.y};
            p2 = ktui::PointF{p3.x + bulge, p3.y};
        } else {
            p0 = ktui::PointF{it_from->second.max_x, (it_from->second.min_y + it_from->second.max_y) * 0.5f};
            p3 = ktui::PointF{it_to->second.min_x, (it_to->second.min_y + it_to->second.max_y) * 0.5f};
            const float ctrl = std::max(24.0f, (p3.x - p0.x) * 0.45f);
            p1 = ktui::PointF{p0.x + ctrl, p0.y};
            p2 = ktui::PointF{p3.x - ctrl, p3.y};
        }
        draw_cubic_bezier(ctx, p0, p1, p2, p3, col, line_w);

        if ((has_hover && edge_hi) || (!has_hover && show_all_edge_pills)) {
            const ktui::PointF mid{
                0.125f * p0.x + 0.375f * p1.x + 0.375f * p2.x + 0.125f * p3.x,
                0.125f * p0.y + 0.375f * p1.y + 0.375f * p2.y + 0.125f * p3.y
            };
            std::string lbl = (e.kind == ktm::ProxyEdgeKind::ProxyToUpstream)
                ? (std::to_string(e.count) + "x")
                : (":" + std::to_string(e.port) + " (" + std::to_string(e.count) + ")");
            const float lw = ktui::TextMeasure::measure(lbl, 10.0f).x + 10.0f;
            const ktui::Rect pill = ktui::Rect::from_xywh(mid.x - lw * 0.5f, mid.y - 8.5f, lw, 17.0f);
            const ktui::Color pill_bg = is_dark ? ktui::Color{0.14f, 0.15f, 0.18f, 0.94f}
                                                : ktui::Color{1.0f, 1.0f, 1.0f, 0.96f};
            ctx.draw_box(pill, pill_bg, hex_rgb(edge_rgb, 0.55f), 8.0f, 1.0f);
            ctx.draw_text(lbl, ktui::PointF{pill.min_x + 5.0f, pill.min_y + 2.0f}, 10.0f, txt_pri);
        }
    }

    // 2. Draw node cards
    for (const auto& cv : cards) {
        const bool is_hovered = (has_hover && cv.id == topo.hovered_id);
        const bool is_related = (!has_hover || hi_nodes.count(cv.id) > 0);
        const float dim = is_related ? 1.0f : 0.38f;

        const ktui::Color card_bg = is_dark
            ? ktui::Color{0.14f, 0.15f, 0.18f, 0.96f * dim}
            : ktui::Color{1.0f, 1.0f, 1.0f, 0.98f * dim};
        const ktui::Color card_border = is_hovered
            ? hex_rgb(cv.accent, 0.95f)
            : (is_dark ? ktui::Color{1.0f, 1.0f, 1.0f, 0.12f * dim}
                       : ktui::Color{0.0f, 0.0f, 0.0f, 0.12f * dim});

        if (is_related) {
            ctx.draw_elevation_shadow(cv.rect, 6.0f, is_dark, is_hovered ? 0.22f : 0.10f);
        }
        ctx.draw_box(cv.rect, card_bg, card_border, 6.0f, is_hovered ? 1.5f : 1.0f);

        // Left tier accent bar
        ctx.draw_rect(
            ktui::Rect::from_xywh(cv.rect.min_x + 1.0f, cv.rect.min_y + 5.0f, 3.0f, std::max(4.0f, cv.rect.height() - 10.0f)),
            hex_rgb(cv.accent, 0.90f * dim), 1.5f, 0.0f);

        float badge_w = 0.0f;
        if (!cv.badge.empty()) {
            badge_w = ktui::TextMeasure::measure(cv.badge, 10.0f).x + 10.0f;
            const ktui::Rect br = ktui::Rect::from_xywh(
                cv.rect.max_x - badge_w - 7.0f,
                cv.rect.min_y + 6.0f,
                badge_w, 17.0f);
            ctx.draw_box(br, hex_rgb(cv.accent, (is_dark ? 0.22f : 0.12f) * dim),
                         hex_rgb(cv.accent, 0.45f * dim), 8.0f, 1.0f);
            ctx.draw_text(cv.badge, ktui::PointF{br.min_x + 5.0f, br.min_y + 2.0f},
                          10.0f, ktui::Color{txt_pri.r, txt_pri.g, txt_pri.b, txt_pri.a * dim});
        }

        const float text_x = cv.rect.min_x + 11.0f;
        const float avail_w = std::max(24.0f, cv.rect.width() - 18.0f - (badge_w > 0.0f ? (badge_w + 8.0f) : 0.0f));
        const bool compact = (cv.rect.height() < 38.0f);
        const std::string t_str = truncate_label(cv.title, avail_w, 12.0f);
        ctx.draw_text(t_str, ktui::PointF{text_x, cv.rect.min_y + (compact ? 6.0f : 7.0f)},
                      12.0f, ktui::Color{txt_pri.r, txt_pri.g, txt_pri.b, txt_pri.a * dim},
                      ktui::FontWeight::SemiBold);

        if (!compact && !cv.subtitle.empty()) {
            const std::string sub_str = truncate_label(cv.subtitle, cv.rect.width() - 20.0f, 10.5f);
            ctx.draw_text(sub_str, ktui::PointF{text_x, cv.rect.min_y + 24.0f},
                          10.5f, ktui::Color{txt_sec.r, txt_sec.g, txt_sec.b, txt_sec.a * dim});
        }
    }

    ctx.pop_clip();
}

} // namespace

ktui::WidgetPtr build_connections_page(UiAppState& state) {
    auto topo = std::make_shared<TopologyViewState>();

    auto format_summary = [&state]() -> std::string {
        uint32_t n_listen = 0, n_out = 0, n_loop = 0;
        if (state.snapshot) {
            for (const auto& c : state.snapshot->connections) {
                switch (ktm::classify_connection(c)) {
                    case ktm::ConnectionDirection::Listening: ++n_listen; break;
                    case ktm::ConnectionDirection::Outbound:  ++n_out; break;
                    case ktm::ConnectionDirection::Loopback:  ++n_loop; break;
                }
            }
        }
        return std::string(KTMT("Listening")) + " " + std::to_string(n_listen) +
               "  ·  " + KTMT("Outbound") + " " + std::to_string(n_out) +
               "  ·  " + KTMT("Loopback") + " " + std::to_string(n_loop);
    };

    auto build_conn_grid = [&state](int filter_mode) -> ktui::WidgetPtr {
        // filter_mode: 0=All, 1=Listening, 2=Outbound, 3=Loopback
        auto conn_by_id = std::make_shared<std::unordered_map<std::string, ktm::NetworkConnectionInfo>>();
        auto update_rows = [&state, conn_by_id, filter_mode](ktui::RenderDataGrid& grid) {
            if (!state.snapshot) return;
            const auto& conns = state.snapshot->connections;

            const std::string q = lower_copy(state.search_query.get());
            std::vector<const ktm::NetworkConnectionInfo*> list;
            list.reserve(conns.size());
            for (const auto& c : conns) {
                const auto dir = ktm::classify_connection(c);
                if (filter_mode == 1 && dir != ktm::ConnectionDirection::Listening) continue;
                if (filter_mode == 2 && dir != ktm::ConnectionDirection::Outbound) continue;
                if (filter_mode == 3 && dir != ktm::ConnectionDirection::Loopback) continue;

                if (!q.empty()) {
                    bool match = lower_copy(c.process_name).find(q) != std::string::npos ||
                                 lower_copy(direction_label(dir)).find(q) != std::string::npos ||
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
                    return ktm::win::compare_strings_native(x, y);
                };
                auto cmp_u32 = [](uint32_t x, uint32_t y) { return (x < y) ? -1 : ((x > y) ? 1 : 0); };

                switch (col) {
                    case 0: ord = cmp_str(a->process_name, b->process_name); break;
                    case 1: ord = cmp_u32(a->pid, b->pid); break;
                    case 2: ord = cmp_u32(static_cast<uint32_t>(ktm::classify_connection(*a)),
                                          static_cast<uint32_t>(ktm::classify_connection(*b))); break;
                    case 3: ord = cmp_str(a->protocol, b->protocol); break;
                    case 4: ord = cmp_str(a->local_addr, b->local_addr); break;
                    case 5: ord = cmp_u32(a->local_port, b->local_port); break;
                    case 6: ord = cmp_str(a->remote_addr, b->remote_addr); break;
                    case 7: ord = cmp_u32(a->remote_port, b->remote_port); break;
                    case 8: ord = cmp_str(a->state, b->state); break;
                    default: break;
                }
                if (ord == 0) ord = cmp_u32(a->local_port, b->local_port);
                return desc ? (ord > 0) : (ord < 0);
            });

            state.conn_sorted_items.clear();
            state.conn_sorted_items.reserve(list.size());
            conn_by_id->clear();
            conn_by_id->reserve(list.size());
            state.conn_row_icons->clear();

            std::vector<ktui::DataGridRow> rows;
            rows.reserve(list.size());
            for (size_t i = 0; i < list.size(); ++i) {
                const auto* c = list[i];
                const auto dir = ktm::classify_connection(*c);
                state.conn_sorted_items.push_back(*c);
                std::string rid = "cn:" + c->protocol + ":" + c->local_addr + ":" + std::to_string(c->local_port) +
                                  ":" + c->remote_addr + ":" + std::to_string(c->remote_port) + ":" + std::to_string(c->pid);
                (*conn_by_id)[rid] = *c;
                (*state.conn_row_icons)[rid] = resolve_row_icon_async(state.engine.icon_cache(), c->process_image_path);

                ktui::DataGridRow r({
                    c->process_name,
                    std::to_string(c->pid),
                    direction_label(dir),
                    c->protocol,
                    c->local_addr,
                    std::to_string(c->local_port),
                    c->remote_addr,
                    c->remote_port > 0 ? std::to_string(c->remote_port) : "*",
                    c->state
                });
                r.id(std::move(rid));
                r.icon_svg("M0 0");
                auto sig_meta = unsigned_binary_name_cell_meta(state, c->process_image_path);
                if (sig_meta.text_color) {
                    r.cell_meta({std::move(sig_meta)});
                }
                rows.push_back(std::move(r));
            }

            grid.set_tree_rows(std::move(rows));
        };

        return ktui::DataGrid()
            .multi_select(false)
            .reserve_scrollbar_space(true)
            .columns({
                ktui::DataGridColumn(KTMT("Processes")).width(190.0f).sortable(true),
                ktui::DataGridColumn("PID").width(64.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Direction")).width(92.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Protocol")).width(64.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Local address")).width(150.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Local port")).width(80.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Remote address")).width(150.0f).sortable(true),
                ktui::DataGridColumn(KTMT("Remote port")).width(80.0f).sortable(true).numeric(true),
                ktui::DataGridColumn(KTMT("Status")).width(110.0f).sortable(true)
            })
            .row_height(density_row_height(state))
            .tabular_nums(true)
            .style(RealIconDataGridStyle(state.conn_row_icons))
            .on_row_selected([&state](size_t idx) {
                state.selected_conn_idx.set(static_cast<int>(idx));
            })
            .context_menu_builder([&state, conn_by_id](const ktui::DataGridContextMenuEvent& ev) -> std::vector<ktui::MenuFlyoutItem> {
                if (ev.vis_row < 0) return {};
                ktm::NetworkConnectionInfo c{};
                bool found = false;
                if (ev.grid && ev.orig_row >= 0 &&
                    static_cast<size_t>(ev.orig_row) < ev.grid->row_visuals().size()) {
                    const std::string& rid = ev.grid->row_visuals()[static_cast<size_t>(ev.orig_row)].row_id;
                    if (auto it = conn_by_id->find(rid); it != conn_by_id->end()) {
                        c = it->second;
                        found = true;
                    }
                }
                if (!found) {
                    if (static_cast<size_t>(ev.vis_row) >= state.conn_sorted_items.size()) return {};
                    c = state.conn_sorted_items[static_cast<size_t>(ev.vis_row)];
                }
                state.selected_conn_idx.set(ev.vis_row);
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
            .bind(state.rev, [update_rows](ktui::RenderDataGrid& g, uint64_t) {
                update_rows(g);
            })
            .bind(state.search_query, [update_rows, last_q = std::make_shared<std::string>(state.search_query.get())](ktui::RenderDataGrid& g, const std::string& q) {
                if (*last_q == q) return;
                *last_q = q;
                update_rows(g);
            });
    };

    auto build_topology_view = [&state, topo]() -> ktui::WidgetPtr {
        rebuild_topology_if_needed(state, *topo, true);

        auto proxy_status_text = [topo]() -> std::string {
            std::string s = std::string(KTMT("System proxy")) + ": ";
            if (topo->graph.system_proxy.enabled && !topo->graph.system_proxy.raw_server.empty()) {
                s += topo->graph.system_proxy.raw_server;
            } else {
                s += KTMT("Off");
            }
            return s;
        };

        return ktui::VStack {
            ktui::HStack {
                ktui::Text(proxy_status_text())
                    .font_size(12.0f)
                    .color(ktui::ThemeContext::current().colors.text_secondary)
                    .bind(state.rev, [&state, topo, proxy_status_text](ktui::RenderText& t, uint64_t) {
                        rebuild_topology_if_needed(state, *topo, false);
                        t.set_text(proxy_status_text());
                    }),
                ktui::Spacer(),
                ktui::Button(topo->frozen ? KTMT("Resume") : KTMT("Freeze"))
                    .variant(ktui::ButtonVariant::Standard)
                    .size(ktui::ButtonSize::Compact)
                    .bind(topo->frozen_state, [](ktui::RenderButton& b, bool f) {
                        b.set_text(f ? KTMT("Resume") : KTMT("Freeze"));
                    })
                    .on_click([&state, topo]() {
                        topo->frozen = !topo->frozen;
                        topo->frozen_state.set(topo->frozen);
                        if (!topo->frozen) {
                            rebuild_topology_if_needed(state, *topo, true);
                            topo->topo_rev.set(topo->topo_rev.get() + 1);
                        }
                    }),
                ktui::Button(KTMT("Copy Mermaid"))
                    .variant(ktui::ButtonVariant::Standard)
                    .size(ktui::ButtonSize::Compact)
                    .svg_path(menu_icons::kCopy)
                    .on_click([topo]() {
                        copy_text_to_clipboard(ktm::export_proxy_topology_mermaid(topo->graph));
                    })
            }
            .align_items(ktui::AlignItems::Center)
            .spacing(8.0f),

            ktui::Expanded {
                ktui::Canvas([topo](ktui::PaintContext& ctx, ktui::Vec2 sz) {
                    paint_proxy_topology(ctx, sz, *topo);
                })
                .height(-1.0f)
                .corner_radius(0.0f)
                .border_width(0.0f)
                .background_color(ktui::Color::transparent())
                .border_color(ktui::Color::transparent())
                .bind(state.rev, [&state, topo](ktui::RenderCanvas& c, uint64_t) {
                    if (topo->frozen) return;
                    rebuild_topology_if_needed(state, *topo, false);
                    c.mark_needs_paint();
                })
                .bind(topo->topo_rev, [](ktui::RenderCanvas& c, uint64_t) {
                    c.mark_needs_paint();
                })
                .on_pointer_move([topo](const ktui::PointerEvent& ev, ktui::Vec2) {
                    std::string hit;
                    for (const auto& h : topo->hits) {
                        if (ev.local_position.x >= h.rect.min_x && ev.local_position.x <= h.rect.max_x &&
                            ev.local_position.y >= h.rect.min_y && ev.local_position.y <= h.rect.max_y) {
                            hit = h.node_id;
                            break;
                        }
                    }
                    if (hit != topo->hovered_id) {
                        topo->hovered_id = std::move(hit);
                        topo->topo_rev.set(topo->topo_rev.get() + 1);
                    }
                })
                .on_pointer_exit([topo]() {
                    if (!topo->hovered_id.empty()) {
                        topo->hovered_id.clear();
                        topo->topo_rev.set(topo->topo_rev.get() + 1);
                    }
                })
                .on_pointer_down([&state, topo](const ktui::PointerEvent& ev, ktui::Vec2) {
                    if (ev.button != ktui::PointerButton::Primary) return;
                    for (const auto& h : topo->hits) {
                        if (ev.local_position.x >= h.rect.min_x && ev.local_position.x <= h.rect.max_x &&
                            ev.local_position.y >= h.rect.min_y && ev.local_position.y <= h.rect.max_y) {
                            if (h.pid != 0) {
                                state.selected_detail_pid.set(h.pid);
                                state.pending_select_detail_pid = h.pid;
                                state.nav_selected.set("details");
                            }
                            break;
                        }
                    }
                })
            }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(8.0f);
    };

    return ktui::Box {
        ktui::VStack {
            ktui::Box {
                ktui::HStack {
                    ktui::Text(KTMT("Connections"))
                        .font_size(14.0f)
                        .font_weight(ktui::FontWeight::SemiBold),
                    ktui::Spacer(),
                    ktui::Text(format_summary())
                        .font_size(12.0f)
                        .tabular_nums(true)
                        .color(ktui::ThemeContext::current().colors.text_secondary)
                        .bind(state.rev, [format_summary](ktui::RenderText& t, uint64_t) {
                            t.set_text(format_summary());
                        })
                }
                .align_items(ktui::AlignItems::Center)
            }
            .padding(2.0f, 4.0f, 2.0f, 4.0f),

            ktui::Expanded {
                ktui::Pivot {
                    ktui::PivotItem(KTMT("All")),
                    ktui::PivotItem(KTMT("Listening")),
                    ktui::PivotItem(KTMT("Outbound")),
                    ktui::PivotItem(KTMT("Loopback")),
                    ktui::PivotItem(KTMT("Proxy topology"))
                }
                .selected_index(state.conn_pivot_idx.get())
                .font_size(14.0f)
                .item_spacing(4.0f)
                .show_divider(true)
                .overflow_mode(ktui::PivotOverflowMode::Scroll)
                .bind_two_way(state.conn_pivot_idx)
                .content_builder([build_conn_grid, build_topology_view](int idx) -> ktui::WidgetPtr {
                    if (idx == 4) return build_topology_view();
                    return build_conn_grid(idx);
                })
            }
        }
        .align_items(ktui::AlignItems::Stretch)
        .spacing(2.0f)
    }
    .padding(6.0f, 12.0f, 8.0f, 12.0f);
}

} // namespace ktm::ui
