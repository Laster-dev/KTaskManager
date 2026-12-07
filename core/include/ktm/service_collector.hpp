#pragma once

#include "ktm/models.hpp"

#include <string>
#include <unordered_map>
#include <vector>

namespace ktm {

class ServiceCollector {
public:
    ServiceCollector() = default;
    ~ServiceCollector() = default;

    void collect(std::vector<ServiceInfo>& out_services);

private:
    struct StaticServiceMeta {
        std::string group;
    };

    std::unordered_map<std::string, StaticServiceMeta> meta_cache_;
};

} // namespace ktm
