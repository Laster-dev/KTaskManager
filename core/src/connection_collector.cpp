#include "ktm/connection_collector.hpp"
#include "ktm/win_utils.hpp"

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <iphlpapi.h>

#include <unordered_map>

namespace ktm {

namespace {

const char* tcp_state_name(DWORD state) noexcept {
    switch (state) {
        case MIB_TCP_STATE_CLOSED:     return "CLOSED";
        case MIB_TCP_STATE_LISTEN:     return "LISTEN";
        case MIB_TCP_STATE_SYN_SENT:   return "SYN_SENT";
        case MIB_TCP_STATE_SYN_RCVD:   return "SYN_RCVD";
        case MIB_TCP_STATE_ESTAB:      return "ESTABLISHED";
        case MIB_TCP_STATE_FIN_WAIT1:  return "FIN_WAIT1";
        case MIB_TCP_STATE_FIN_WAIT2:  return "FIN_WAIT2";
        case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE_WAIT";
        case MIB_TCP_STATE_CLOSING:    return "CLOSING";
        case MIB_TCP_STATE_LAST_ACK:   return "LAST_ACK";
        case MIB_TCP_STATE_TIME_WAIT:  return "TIME_WAIT";
        case MIB_TCP_STATE_DELETE_TCB: return "DELETE_TCB";
        default:                       return "UNKNOWN";
    }
}

std::string fmt_ipv4(DWORD addr_net) {
    char buf[INET_ADDRSTRLEN]{};
    IN_ADDR ia{};
    ia.S_un.S_addr = addr_net;
    if (::inet_ntop(AF_INET, &ia, buf, sizeof(buf))) {
        return buf;
    }
    return "0.0.0.0";
}

std::string fmt_ipv6(const UCHAR addr[16]) {
    char buf[INET6_ADDRSTRLEN]{};
    if (::inet_ntop(AF_INET6, addr, buf, sizeof(buf))) {
        return buf;
    }
    return "::";
}

uint16_t net_port(DWORD raw) noexcept {
    return ::ntohs(static_cast<u_short>(raw & 0xFFFFu));
}

} // namespace

void ConnectionCollector::collect(const std::vector<ProcessInfo>& processes,
                                  std::vector<NetworkConnectionInfo>& out_connections) {
    out_connections.clear();

    std::unordered_map<uint32_t, const ProcessInfo*> pid_map;
    pid_map.reserve(processes.size());
    for (const auto& p : processes) {
        pid_map.emplace(p.pid, &p);
    }

    auto fill_proc = [&](NetworkConnectionInfo& c) {
        auto it = pid_map.find(c.pid);
        if (it != pid_map.end()) {
            c.process_name = it->second->name;
            c.process_image_path = it->second->image_path;
        } else if (c.pid == 0) {
            c.process_name = "System Idle Process";
        } else if (c.pid == 4) {
            c.process_name = "System";
        } else {
            c.process_name = "PID " + std::to_string(c.pid);
        }
    };

    // 1. TCPv4
    {
        ULONG sz = 0;
        if (::GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
            std::vector<uint8_t> buf(sz);
            if (::GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    NetworkConnectionInfo c;
                    c.protocol = "TCP";
                    c.local_addr = fmt_ipv4(row.dwLocalAddr);
                    c.local_port = net_port(row.dwLocalPort);
                    c.remote_addr = fmt_ipv4(row.dwRemoteAddr);
                    c.remote_port = (row.dwState == MIB_TCP_STATE_LISTEN) ? 0 : net_port(row.dwRemotePort);
                    c.state = tcp_state_name(row.dwState);
                    c.pid = row.dwOwningPid;
                    c.local_addr_v4 = row.dwLocalAddr;
                    c.remote_addr_v4 = row.dwRemoteAddr;
                    fill_proc(c);
                    out_connections.push_back(std::move(c));
                }
            }
        }
    }

    // 2. TCPv6
    {
        ULONG sz = 0;
        if (::GetExtendedTcpTable(nullptr, &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
            std::vector<uint8_t> buf(sz);
            if (::GetExtendedTcpTable(buf.data(), &sz, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    NetworkConnectionInfo c;
                    c.protocol = "TCPv6";
                    c.local_addr = fmt_ipv6(row.ucLocalAddr);
                    c.local_port = net_port(row.dwLocalPort);
                    c.remote_addr = fmt_ipv6(row.ucRemoteAddr);
                    c.remote_port = (row.dwState == MIB_TCP_STATE_LISTEN) ? 0 : net_port(row.dwRemotePort);
                    c.state = tcp_state_name(row.dwState);
                    c.pid = row.dwOwningPid;
                    fill_proc(c);
                    out_connections.push_back(std::move(c));
                }
            }
        }
    }

    // 3. UDPv4
    {
        ULONG sz = 0;
        if (::GetExtendedUdpTable(nullptr, &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
            std::vector<uint8_t> buf(sz);
            if (::GetExtendedUdpTable(buf.data(), &sz, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    NetworkConnectionInfo c;
                    c.protocol = "UDP";
                    c.local_addr = fmt_ipv4(row.dwLocalAddr);
                    c.local_port = net_port(row.dwLocalPort);
                    c.remote_addr = "*";
                    c.remote_port = 0;
                    c.state = "-";
                    c.pid = row.dwOwningPid;
                    fill_proc(c);
                    out_connections.push_back(std::move(c));
                }
            }
        }
    }

    // 4. UDPv6
    {
        ULONG sz = 0;
        if (::GetExtendedUdpTable(nullptr, &sz, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && sz > 0) {
            std::vector<uint8_t> buf(sz);
            if (::GetExtendedUdpTable(buf.data(), &sz, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                const auto* tbl = reinterpret_cast<const MIB_UDP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                    const auto& row = tbl->table[i];
                    NetworkConnectionInfo c;
                    c.protocol = "UDPv6";
                    c.local_addr = fmt_ipv6(row.ucLocalAddr);
                    c.local_port = net_port(row.dwLocalPort);
                    c.remote_addr = "*";
                    c.remote_port = 0;
                    c.state = "-";
                    c.pid = row.dwOwningPid;
                    fill_proc(c);
                    out_connections.push_back(std::move(c));
                }
            }
        }
    }
}

Status ConnectionCollector::close_tcp_connection(uint32_t local_addr_v4,
                                                 uint16_t local_port,
                                                 uint32_t remote_addr_v4,
                                                 uint16_t remote_port) {
    MIB_TCPROW row{};
    row.dwState = MIB_TCP_STATE_DELETE_TCB;
    row.dwLocalAddr = local_addr_v4;
    row.dwLocalPort = ::htons(local_port);
    row.dwRemoteAddr = remote_addr_v4;
    row.dwRemotePort = ::htons(remote_port);

    DWORD rc = ::SetTcpEntry(&row);
    if (rc == NO_ERROR) {
        return Status::success();
    }
    return Status::error(rc == ERROR_ACCESS_DENIED ? ErrorCode::AccessDenied : ErrorCode::SystemError,
                         rc, "SetTcpEntry: " + win::format_win32_error(rc));
}

} // namespace ktm
