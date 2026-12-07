#pragma once

#include "ktm/models.hpp"
#include "ktm/types.hpp"

#include <cstdint>
#include <vector>

namespace ktm {

class ConnectionCollector {
public:
    void collect(const std::vector<ProcessInfo>& processes,
                 std::vector<NetworkConnectionInfo>& out_connections);

    static Status close_tcp_connection(uint32_t local_addr_v4,
                                       uint16_t local_port,
                                       uint32_t remote_addr_v4,
                                       uint16_t remote_port);
};

} // namespace ktm
