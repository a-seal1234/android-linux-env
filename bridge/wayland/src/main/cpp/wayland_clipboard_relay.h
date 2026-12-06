#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class WaylandSurfaceServer;

/**
 * Connects as a Wayland client to the nested compositor socket (wayland-1 / wayland-2)
 * in socketDir and bridges clipboard selection via zwlr_data_control_manager_v1
 * with WaylandSurfaceServer (which syncs with Android ClipboardManager).
 */
class WaylandClipboardRelay {
public:
    WaylandClipboardRelay() = default;
    ~WaylandClipboardRelay();

    void start(const std::string& socketDir, WaylandSurfaceServer* server);
    void stop();
    void notifyHostClipboard(const std::string& mime, const std::vector<uint8_t>& data);

private:
    void runLoop();
    bool tryConnect();
    void disconnect();
    void wakeLoop();

    void sendPacket(const std::vector<uint8_t>& buf, int fdToSend = -1);
    void sendBind(uint32_t name, const char* iface, uint32_t version, uint32_t newId);
    void pushSelectionToCompositor(const std::string& mime, const std::vector<uint8_t>& data);
    void handleMessage(uint32_t objId, uint16_t opcode, const uint8_t* payload, size_t payloadLen);

    std::string m_socketDir;
    WaylandSurfaceServer* m_server{nullptr};
    std::atomic<bool> m_running{false};
    std::thread m_thread;

    int m_wakeReadFd{-1};
    int m_wakeWriteFd{-1};
    int m_sockFd{-1};

    std::mutex m_pendingMutex;
    bool m_hasPendingHost{false};
    std::string m_pendingMime;
    std::vector<uint8_t> m_pendingBytes;

    // Protocol state (owned by relay thread)
    uint32_t m_nextObjId{4};
    uint32_t m_seatId{0};
    uint32_t m_mgrId{0};
    uint32_t m_devId{0};
    uint32_t m_activeSourceId{0};
    std::unordered_map<uint32_t, std::vector<std::string>> m_offerMimes;
    std::unordered_map<uint32_t, std::vector<uint8_t>> m_sourceBytes;
    std::vector<uint8_t> m_rxBuf;
    std::deque<int> m_rxFds;
};
