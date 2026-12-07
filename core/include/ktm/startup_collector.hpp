#pragma once

#include "ktm/models.hpp"

#include <vector>

namespace ktm {

class StartupCollector {
public:
    StartupCollector() = default;
    ~StartupCollector() = default;

    void collect(std::vector<StartupAppInfo>& out_items);
};

} // namespace ktm
