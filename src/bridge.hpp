#pragma once

#include "hypr_monitors.hpp"
#include "virtual_input.hpp"

#include <atomic>
#include <cstdint>
#include <gio/gio.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace uuyc_bridge {

class BridgeService {
  public:
    static BridgeService& instance();

    void start();
    void stop();

    // Internal handlers runs on worker GMainLoop thread
    void handleDisplayMethod(GDBusMethodInvocation* inv, const char* method, GVariant* params);
    GVariant* handleDisplayGetProp(const char* prop);

    void handleRdRootMethod(GDBusMethodInvocation* inv, const char* method, GVariant* params);
    GVariant* handleRdRootGetProp(const char* prop);

    void handleRdSessionMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant* params);
    GVariant* handleRdSessionGetProp(const std::string& objPath, const char* prop);

    void handleScRootMethod(GDBusMethodInvocation* inv, const char* method, GVariant* params);
    GVariant* handleScRootGetProp(const char* prop);

    void handleScSessionMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant* params);

    void handleScStreamMethod(const std::string& objPath, GDBusMethodInvocation* inv, const char* method, GVariant* params);
    GVariant* handleScStreamGetProp(const std::string& objPath, const char* prop);

    bool onHyprEventFd(GIOCondition cond);
    bool onPipeWireFd(GIOCondition cond);
    void ensureMonitorsAwake(bool throttled = false);
    void updatePipeWireKeepAwake();
    bool hasActiveVideoConsumer() const;
    void onRearmLockBlankTimeout();

  private:
    struct PwWatchState;

    BridgeService();
    ~BridgeService();

    struct StreamState {
        std::string objectPath;
        std::string scSessionPath;
        std::string connector;
        uint32_t    cursorMode    = 2;
        int32_t     posX          = 0;
        int32_t     posY          = 0;
        int32_t     width         = 1920;
        int32_t     height        = 1080;
        double      scale         = 1.0;
        uint32_t    transform     = 0;
        guint       regId         = 0;
        bool        started       = false;
        bool        stopped       = false;
        uint32_t    pwNodeId      = 0;
        std::string xdphSessionPath;
    };

    struct ScSessionState {
        std::string              objectPath;
        std::string              linkedRdSessionId;
        guint                    regId   = 0;
        bool                     started = false;
        bool                     closed  = false;
        std::vector<std::string> streamPaths;
    };

    struct RdSessionState {
        std::string objectPath;
        std::string sessionId;
        guint       regId   = 0;
        bool        started = false;
        bool        closed  = false;
    };

    void workerLoop();
    bool registerRootObjects();
    void unregisterAllObjects(bool closingFromUnload);
    bool startStreamPortal(StreamState& st);
    void closeStreamPortal(StreamState& st);
    void stopScSession(const std::string& scPath, bool emitClosed);
    void stopRdSession(const std::string& rdPath, bool emitClosed);
    void connectHyprEventSocket();
    void refreshCachedMonitors();
    void syncStreamsFromMonitors();
    void initPipeWireWatch();
    void shutdownPipeWireWatch();
    void trackPipeWireNode(uint32_t nodeId);
    void untrackPipeWireNode(uint32_t nodeId);
    void syncPipeWireNodeBindings();

    std::atomic<bool> running_{false};
    std::thread       worker_;

    std::mutex    loopMtx_;
    bool          stopRequested_ = false;
    GMainContext* mainCtx_       = nullptr;
    GMainLoop*    mainLoop_      = nullptr;

    GDBusConnection* conn_ = nullptr;
    GDBusNodeInfo*   displayNode_   = nullptr;
    GDBusNodeInfo*   rdRootNode_    = nullptr;
    GDBusNodeInfo*   rdSessionNode_ = nullptr;
    GDBusNodeInfo*   scRootNode_    = nullptr;
    GDBusNodeInfo*   scSessionNode_ = nullptr;
    GDBusNodeInfo*   scStreamNode_  = nullptr;

    guint displayRegId_ = 0;
    guint rdRootRegId_  = 0;
    guint scRootRegId_  = 0;

    int      hyprEventFd_     = -1;
    GSource* hyprEventSource_ = nullptr;

    uint32_t                 displaySerial_            = 1;
    uint64_t                 nextId_                   = 1;
    bool                     xwaylandForceZeroScaling_ = true;
    std::vector<MonitorInfo> cachedMonitors_;

    std::map<std::string, std::unique_ptr<RdSessionState>> rdSessions_;
    std::map<std::string, std::unique_ptr<ScSessionState>> scSessions_;
    std::map<std::string, std::unique_ptr<StreamState>>    streams_;

    VirtualInput virtualInput_;
    int64_t      lastInputDpmsCheckUs_ = 0;
    std::unique_ptr<PwWatchState> pwWatch_;
};

} // namespace uuyc_bridge
