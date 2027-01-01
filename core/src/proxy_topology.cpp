#include "ktm/proxy_topology.hpp"
#include "ktm/win_utils.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace ktm {

namespace {

bool is_tcp_protocol(const std::string& proto) noexcept {
    return proto == "TCP" || proto == "TCPv6";
}

bool is_unspecified_address(const std::string& addr) noexcept {
    return addr.empty() || addr == "0.0.0.0" || addr == "::" || addr == "*";
}

std::string sanitize_mermaid_label(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '[' || c == ']' || c == '<' || c == '>' || c == '\r' || c == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string sanitize_mermaid_id(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

} // namespace

bool is_loopback_address(const std::string& addr) noexcept {
    if (addr == "::1" || addr == "localhost") return true;
    if (addr.rfind("127.", 0) == 0) return true;
    if (addr.rfind("::ffff:127.", 0) == 0) return true;
    return false;
}

ConnectionDirection classify_connection(const NetworkConnectionInfo& conn) noexcept {
    if (!is_tcp_protocol(conn.protocol)) {
        return ConnectionDirection::Listening;
    }
    if (conn.state == "LISTEN") {
        return ConnectionDirection::Listening;
    }
    if (conn.remote_port == 0 && is_unspecified_address(conn.remote_addr)) {
        return ConnectionDirection::Listening;
    }
    if (is_loopback_address(conn.remote_addr) ||
        (!is_unspecified_address(conn.local_addr) && conn.local_addr == conn.remote_addr)) {
        return ConnectionDirection::Loopback;
    }
    return ConnectionDirection::Outbound;
}

std::vector<uint16_t> parse_local_proxy_ports(const std::string& raw_server) {
    std::set<uint16_t> ports;
    size_t pos = 0;
    while (pos < raw_server.size()) {
        size_t semi = raw_server.find(';', pos);
        if (semi == std::string::npos) semi = raw_server.size();
        std::string token = raw_server.substr(pos, semi - pos);
        pos = semi + 1;

        // Strip scheme prefix like "http=" or "https=" or "socks="
        if (size_t eq = token.find('='); eq != std::string::npos) {
            token = token.substr(eq + 1);
        }
        // Strip URI scheme like "http://" or "socks5://"
        if (size_t scheme = token.find("://"); scheme != std::string::npos) {
            token = token.substr(scheme + 3);
        }
        // Strip trailing path
        if (size_t slash = token.find('/'); slash != std::string::npos) {
            token.resize(slash);
        }
        // Trim spaces
        while (!token.empty() && token.front() == ' ') token.erase(token.begin());
        while (!token.empty() && token.back() == ' ') token.pop_back();
        if (token.empty()) continue;

        std::string host;
        std::string port_str;
        if (token.front() == '[') {
            size_t rb = token.find(']');
            if (rb == std::string::npos || rb + 2 > token.size() || token[rb + 1] != ':') continue;
            host = token.substr(1, rb - 1);
            port_str = token.substr(rb + 2);
        } else {
            size_t colon = token.rfind(':');
            if (colon == std::string::npos) continue;
            host = token.substr(0, colon);
            port_str = token.substr(colon + 1);
        }

        std::string host_l = win::to_lower_ascii(host);
        if (!is_loopback_address(host_l) && host_l != "0.0.0.0" && host_l != "::") {
            continue;
        }
        char* endp = nullptr;
        unsigned long p = std::strtoul(port_str.c_str(), &endp, 10);
        if (endp && *endp == '\0' && p > 0 && p <= 65535) {
            ports.insert(static_cast<uint16_t>(p));
        }
    }
    return std::vector<uint16_t>(ports.begin(), ports.end());
}

SystemProxyInfo query_system_proxy() {
    SystemProxyInfo info;
#ifdef _WIN32
    constexpr const wchar_t* kKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
    DWORD enabled = 0;
    if (win::read_reg_dword(HKEY_CURRENT_USER, kKey, L"ProxyEnable", enabled)) {
        info.enabled = (enabled != 0);
    }
    std::wstring wserver;
    if (win::read_reg_wstring(HKEY_CURRENT_USER, kKey, L"ProxyServer", wserver)) {
        info.raw_server = win::wide_to_utf8(wserver);
        if (info.enabled) {
            info.local_ports = parse_local_proxy_ports(info.raw_server);
        }
    }
#endif
    return info;
}

ProxyTopologyGraph build_proxy_topology(
    const std::vector<NetworkConnectionInfo>& connections,
    const SystemProxyInfo& sys_proxy) {
    ProxyTopologyGraph graph;
    graph.system_proxy = sys_proxy;

    struct ListenerEntry {
        uint32_t pid = 0;
        std::string process_name;
        uint16_t port = 0;
    };

    // Map local TCP listening port -> listener info
    std::unordered_map<uint16_t, ListenerEntry> listeners_by_port;
    std::unordered_map<uint32_t, std::string> pid_names;

    for (const auto& c : connections) {
        if (!c.process_name.empty()) {
            pid_names.emplace(c.pid, c.process_name);
        }
        const auto dir = classify_connection(c);
        switch (dir) {
            case ConnectionDirection::Listening:
                ++graph.total_listening;
                if (is_tcp_protocol(c.protocol) && c.state == "LISTEN" && c.local_port > 0) {
                    listeners_by_port.emplace(c.local_port, ListenerEntry{c.pid, c.process_name, c.local_port});
                }
                break;
            case ConnectionDirection::Outbound:
                ++graph.total_outbound;
                break;
            case ConnectionDirection::Loopback:
                ++graph.total_loopback;
                break;
        }
    }

    std::unordered_set<uint16_t> sys_proxy_ports(
        sys_proxy.local_ports.begin(), sys_proxy.local_ports.end());

    // 1. Identify local proxy PIDs & raw loopback hops (client_pid -> listener_pid : port)
    struct HopKey {
        uint32_t from_pid;
        uint32_t to_pid;
        uint16_t port;
        bool operator==(const HopKey& o) const noexcept {
            return from_pid == o.from_pid && to_pid == o.to_pid && port == o.port;
        }
    };
    struct HopHash {
        size_t operator()(const HopKey& k) const noexcept {
            return (static_cast<size_t>(k.from_pid) * 1315423911u) ^
                   (static_cast<size_t>(k.to_pid) << 16) ^ k.port;
        }
    };

    std::unordered_map<HopKey, uint32_t, HopHash> loopback_hops;
    std::unordered_map<uint32_t, std::set<uint16_t>> proxy_ports_by_pid;
    std::unordered_set<uint32_t> proxy_pids;

    // Include any listener matching configured Windows System Proxy port
    for (uint16_t sp : sys_proxy_ports) {
        if (auto it = listeners_by_port.find(sp); it != listeners_by_port.end()) {
            proxy_pids.insert(it->second.pid);
            proxy_ports_by_pid[it->second.pid].insert(sp);
        }
    }

    // Match active loopback connections hitting a local TCP listener
    for (const auto& c : connections) {
        if (classify_connection(c) != ConnectionDirection::Loopback) continue;
        if (c.remote_port == 0) continue;
        auto it = listeners_by_port.find(c.remote_port);
        if (it == listeners_by_port.end()) continue;
        const uint32_t target_pid = it->second.pid;
        if (c.pid == target_pid) continue;

        loopback_hops[HopKey{c.pid, target_pid, c.remote_port}] += 1;
        proxy_pids.insert(target_pid);
        proxy_ports_by_pid[target_pid].insert(c.remote_port);
    }

    if (proxy_pids.empty()) {
        return graph;
    }

    // 2. Build ProxyNode map
    std::unordered_map<uint32_t, ProxyNode> proxy_map;
    for (uint32_t pid : proxy_pids) {
        ProxyNode pn;
        pn.pid = pid;
        if (auto it = pid_names.find(pid); it != pid_names.end()) {
            pn.process_name = it->second;
        } else {
            pn.process_name = "PID " + std::to_string(pid);
        }
        if (auto pit = proxy_ports_by_pid.find(pid); pit != proxy_ports_by_pid.end()) {
            pn.listen_ports.assign(pit->second.begin(), pit->second.end());
            for (uint16_t port : pn.listen_ports) {
                if (sys_proxy_ports.count(port) > 0) {
                    pn.is_system_proxy = true;
                    break;
                }
            }
        }
        proxy_map.emplace(pid, std::move(pn));
    }

    // 3. Classify loopback hops into Client->Proxy or Proxy->Proxy
    std::unordered_map<uint32_t, ProxyClientNode> client_map;
    for (const auto& [hop, count] : loopback_hops) {
        const bool from_is_proxy = (proxy_pids.count(hop.from_pid) > 0);
        proxy_map[hop.to_pid].inbound_connections += count;
        if (from_is_proxy) {
            proxy_map[hop.from_pid].outbound_connections += count;
            graph.edges.push_back(ProxyTopologyEdge{
                ProxyEdgeKind::ProxyToProxy,
                "p:" + std::to_string(hop.from_pid),
                "p:" + std::to_string(hop.to_pid),
                hop.port,
                count
            });
        } else {
            auto& cn = client_map[hop.from_pid];
            if (cn.pid == 0 && cn.process_name.empty()) {
                cn.pid = hop.from_pid;
                if (auto it = pid_names.find(hop.from_pid); it != pid_names.end()) {
                    cn.process_name = it->second;
                } else {
                    cn.process_name = "PID " + std::to_string(hop.from_pid);
                }
            }
            cn.total_connections += count;
            graph.edges.push_back(ProxyTopologyEdge{
                ProxyEdgeKind::ClientToProxy,
                "c:" + std::to_string(hop.from_pid),
                "p:" + std::to_string(hop.to_pid),
                hop.port,
                count
            });
        }
    }

    // 4. Collect Outbound upstream connections originating from proxy PIDs
    struct OutKey {
        uint32_t proxy_pid;
        std::string endpoint;
        bool operator==(const OutKey& o) const noexcept {
            return proxy_pid == o.proxy_pid && endpoint == o.endpoint;
        }
    };
    struct OutHash {
        size_t operator()(const OutKey& k) const noexcept {
            return std::hash<std::string>{}(k.endpoint) ^ (static_cast<size_t>(k.proxy_pid) * 2654435761u);
        }
    };

    std::unordered_map<OutKey, uint32_t, OutHash> proxy_out_edges;
    std::unordered_map<std::string, ProxyUpstreamNode> upstream_map;

    for (const auto& c : connections) {
        if (proxy_pids.count(c.pid) == 0) continue;
        if (classify_connection(c) != ConnectionDirection::Outbound) continue;
        std::string ep = c.remote_addr + ":" + std::to_string(c.remote_port);
        proxy_out_edges[OutKey{c.pid, ep}] += 1;
        auto& un = upstream_map[ep];
        if (un.endpoint.empty()) {
            un.endpoint = ep;
            un.remote_addr = c.remote_addr;
            un.remote_port = c.remote_port;
        }
        un.total_connections += 1;
        proxy_map[c.pid].outbound_connections += 1;
    }

    for (const auto& [ok, count] : proxy_out_edges) {
        const auto& un = upstream_map[ok.endpoint];
        graph.edges.push_back(ProxyTopologyEdge{
            ProxyEdgeKind::ProxyToUpstream,
            "p:" + std::to_string(ok.proxy_pid),
            "u:" + ok.endpoint,
            un.remote_port,
            count
        });
    }

    // 5. Materialize & sort deterministically
    graph.clients.reserve(client_map.size());
    for (auto& [pid, cn] : client_map) graph.clients.push_back(std::move(cn));
    std::sort(graph.clients.begin(), graph.clients.end(), [](const ProxyClientNode& a, const ProxyClientNode& b) {
        if (a.total_connections != b.total_connections) return a.total_connections > b.total_connections;
        return a.process_name < b.process_name;
    });

    graph.proxies.reserve(proxy_map.size());
    for (auto& [pid, pn] : proxy_map) graph.proxies.push_back(std::move(pn));
    std::sort(graph.proxies.begin(), graph.proxies.end(), [](const ProxyNode& a, const ProxyNode& b) {
        if (a.is_system_proxy != b.is_system_proxy) return a.is_system_proxy > b.is_system_proxy;
        const uint32_t ta = a.inbound_connections + a.outbound_connections;
        const uint32_t tb = b.inbound_connections + b.outbound_connections;
        if (ta != tb) return ta > tb;
        return a.process_name < b.process_name;
    });

    graph.upstreams.reserve(upstream_map.size());
    for (auto& [ep, un] : upstream_map) graph.upstreams.push_back(std::move(un));
    std::sort(graph.upstreams.begin(), graph.upstreams.end(), [](const ProxyUpstreamNode& a, const ProxyUpstreamNode& b) {
        if (a.total_connections != b.total_connections) return a.total_connections > b.total_connections;
        return a.endpoint < b.endpoint;
    });

    return graph;
}

std::string export_proxy_topology_mermaid(const ProxyTopologyGraph& graph) {
    std::ostringstream oss;
    oss << "flowchart LR\n";
    for (const auto& c : graph.clients) {
        oss << "    " << sanitize_mermaid_id("c_" + std::to_string(c.pid))
            << "[\"" << sanitize_mermaid_label(c.process_name)
            << " (PID " << c.pid << ")\"]\n";
    }
    for (const auto& p : graph.proxies) {
        std::string ports;
        for (size_t i = 0; i < p.listen_ports.size(); ++i) {
            if (i > 0) ports += ",";
            ports += ":" + std::to_string(p.listen_ports[i]);
        }
        oss << "    " << sanitize_mermaid_id("p_" + std::to_string(p.pid))
            << "[\"" << sanitize_mermaid_label(p.process_name);
        if (!ports.empty()) oss << " " << ports;
        if (p.is_system_proxy) oss << " [System Proxy]";
        oss << "\"]\n";
    }
    for (const auto& u : graph.upstreams) {
        oss << "    " << sanitize_mermaid_id("u_" + u.endpoint)
            << "[\"" << sanitize_mermaid_label(u.endpoint) << "\"]\n";
    }
    for (const auto& e : graph.edges) {
        std::string from = sanitize_mermaid_id(e.from_id);
        std::string to = sanitize_mermaid_id(e.to_id);
        oss << "    " << from << " -->|\"";
        if (e.kind == ProxyEdgeKind::ProxyToUpstream) {
            oss << e.count << " conn";
        } else {
            oss << ":" << e.port << " (" << e.count << ")";
        }
        oss << "\"| " << to << "\n";
    }
    return oss.str();
}

} // namespace ktm
