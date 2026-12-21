#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace uuyc_bridge {

struct MonitorMode {
    std::string id;
    int32_t     width       = 1920;
    int32_t     height      = 1080;
    double      refreshRate = 60.0;
    bool        isCurrent   = false;
    bool        isPreferred = false;
};

struct MonitorInfo {
    std::string              connector;
    std::string              vendor;
    std::string              product;
    std::string              serial;
    std::string              description;
    int32_t                  x           = 0;
    int32_t                  y           = 0;
    int32_t                  width       = 1920;
    int32_t                  height      = 1080;
    double                   refreshRate = 60.0;
    double                   scale       = 1.0;
    uint32_t                 transform   = 0;
    bool                     isBuiltin   = false;
    bool                     focused     = false;
    bool                     dpmsStatus  = true;
    std::vector<MonitorMode> modes;
};

std::string              resolveHyprlandSocketDir();
std::vector<MonitorInfo> queryHyprlandMonitors();
bool                     wakeHyprlandMonitorsIfNeeded();
std::string              queryActiveXkbLayout();

} // namespace uuyc_bridge
