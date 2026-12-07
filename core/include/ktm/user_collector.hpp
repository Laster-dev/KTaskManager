#pragma once

#include "ktm/models.hpp"

#include <vector>

namespace ktm {

class UserCollector {
public:
    UserCollector() = default;
    ~UserCollector() = default;

    void collect(
        const std::vector<ProcessInfo>& processes,
        std::vector<UserSessionInfo>& out_users);
};

} // namespace ktm
