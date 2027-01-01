#pragma once

#include "ktm/models.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ktm {

enum class ConnectionDirection : uint8_t {
    Listening = 0, // TCP LISTEN or UDP bound listener
    Outbound,      // Non-LISTEN TCP to non-loopback remote
    Loopback       // Non-LISTEN TCP to loopback (127.x.x.x / ::1)
};

[[nodiscard]] bool is_loopback_address(const std::string& addr) noexcept;
[[nodiscard]] ConnectionDirection classify_connection(const NetworkConnectionInfo& conn) noexcept;

struct SystemProxyInfo {
    bool enabled = false;
    std::string raw_server;
    std::vector<uint16_t> local_ports;
};

[[nodiscard]] SystemProxyInfo query_system_proxy();
[[nodiscard]] std::vector<uint16_t> parse_local_proxy_ports(const std::string& raw_server);

struct ProxyClientNode {
    uint32_t pid = 0;
    std::string process_name;
    uint32_t total_connections = 0;
};

struct ProxyNode {
    uint32_t pid = 0;
    std::string process_name;
    std::vector<uint16_t> listen_ports;
    bool is_system_proxy = false;
    uint32_t inbound_connections = 0;
    uint32_t outbound_connections = 0;
};

struct ProxyUpstreamNode {
    std::string endpoint; // "addr:port"
    std::string remote_addr;
    uint16_t remote_port = 0;
    uint32_t total_connections = 0;
};

enum class ProxyEdgeKind : uint8_t {
    ClientToProxy = 0,
    ProxyToProxy,
    ProxyToUpstream
};

struct ProxyTopologyEdge {
    ProxyEdgeKind kind = ProxyEdgeKind::ClientToProxy;
    std::string from_id;
    std::string to_id;
    uint16_t port = 0;
    uint32_t count = 0;
};

struct ProxyTopologyGraph {
    SystemProxyInfo system_proxy;
    std::vector<ProxyClientNode> clients;
    std::vector<ProxyNode> proxies;
    std::vector<ProxyUpstreamNode> upstreams;
    std::vector<ProxyTopologyEdge> edges;
    uint32_t total_listening = 0;
    uint32_t total_outbound = 0;
    uint32_t total_loopback = 0;
};

[[nodiscard]] ProxyTopologyGraph build_proxy_topology(
    const std::vector<NetworkConnectionInfo>& connections,
    const SystemProxyInfo& sys_proxy);

[[nodiscard]] std::string export_proxy_topology_mermaid(const ProxyTopologyGraph& graph);

} // namespace ktm
