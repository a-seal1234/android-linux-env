#include "wayland_clipboard_relay.h"
#include "wayland_bridge_internal.h"

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

constexpr uint32_t kDisplayId = 1;
constexpr uint32_t kRegistryId = 2;
constexpr uint32_t kSyncCallbackId = 3;

void appendUint32(std::vector<uint8_t>& buf, uint32_t v) {
    const size_t off = buf.size();
    buf.resize(off + 4);
    std::memcpy(buf.data() + off, &v, 4);
}

void appendString(std::vector<uint8_t>& buf, const std::string& s) {
    uint32_t len = static_cast<uint32_t>(s.size() + 1);
    appendUint32(buf, len);
    const size_t off = buf.size();
    const size_t padded = (len + 3u) & ~3u;
    buf.resize(off + padded, 0);
    std::memcpy(buf.data() + off, s.data(), s.size());
}

std::vector<uint8_t> makeMsg(uint32_t objId, uint16_t opcode, const std::vector<uint8_t>& body = {}) {
    std::vector<uint8_t> msg(8 + body.size());
    std::memcpy(msg.data(), &objId, 4);
    uint32_t sizeAndOp = (static_cast<uint32_t>(msg.size()) << 16) | static_cast<uint32_t>(opcode);
    std::memcpy(msg.data() + 4, &sizeAndOp, 4);
    if (!body.empty()) {
        std::memcpy(msg.data() + 8, body.data(), body.size());
    }
    return msg;
}

bool readUint32(const uint8_t* p, size_t len, size_t& off, uint32_t& out) {
    if (off + 4 > len) return false;
    std::memcpy(&out, p + off, 4);
    off += 4;
    return true;
}

bool readString(const uint8_t* p, size_t len, size_t& off, std::string& out) {
    uint32_t strLen = 0;
    if (!readUint32(p, len, off, strLen)) return false;
    if (strLen == 0) {
        out.clear();
        return true;
    }
    size_t padded = (static_cast<size_t>(strLen) + 3u) & ~3u;
    if (off + padded > len) return false;
    out.assign(reinterpret_cast<const char*>(p + off), strLen - 1);
    off += padded;
    return true;
}

} // namespace

WaylandClipboardRelay::~WaylandClipboardRelay() {
    stop();
}

void WaylandClipboardRelay::start(const std::string& socketDir, WaylandSurfaceServer* server) {
    stop();
    m_socketDir = socketDir;
    m_server = server;

    int wakePipe[2] = {-1, -1};
    if (pipe2(wakePipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        LOGE("ClipboardRelay: pipe2 failed: %s", strerror(errno));
        return;
    }
    m_wakeReadFd = wakePipe[0];
    m_wakeWriteFd = wakePipe[1];

    m_running.store(true);
    m_thread = std::thread(&WaylandClipboardRelay::runLoop, this);
}

void WaylandClipboardRelay::stop() {
    if (!m_running.exchange(false)) {
        if (m_thread.joinable()) m_thread.join();
        return;
    }
    wakeLoop();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    disconnect();
    if (m_wakeReadFd >= 0) { close(m_wakeReadFd); m_wakeReadFd = -1; }
    if (m_wakeWriteFd >= 0) { close(m_wakeWriteFd); m_wakeWriteFd = -1; }
}

void WaylandClipboardRelay::wakeLoop() {
    if (m_wakeWriteFd >= 0) {
        uint8_t b = 1;
        ssize_t r = write(m_wakeWriteFd, &b, 1);
        (void)r;
    }
}

void WaylandClipboardRelay::notifyHostClipboard(const std::string& mime, const std::vector<uint8_t>& data) {
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        m_hasPendingHost = true;
        m_pendingMime = mime;
        m_pendingBytes = data;
    }
    // TASK-064: liveness marker — the host clipboard reached the relay and is queued
    // for delivery to the compositor (followed by "selection pushed" once bound).
    LOGI("ClipboardRelay: host clipboard queued (mime=%s, %zu bytes)", mime.c_str(), data.size());
    wakeLoop();
}

void WaylandClipboardRelay::disconnect() {
    if (m_sockFd >= 0) {
        close(m_sockFd);
        m_sockFd = -1;
    }
    for (int fd : m_rxFds) {
        if (fd >= 0) close(fd);
    }
    m_rxFds.clear();
    m_rxBuf.clear();
    m_offerMimes.clear();
    m_sourceBytes.clear();
    m_nextObjId = 4;
    m_seatId = 0;
    m_mgrId = 0;
    m_devId = 0;
    m_activeSourceId = 0;
}

bool WaylandClipboardRelay::tryConnect() {
    for (int idx = 1; idx <= 3; ++idx) {
        std::string path = m_socketDir + "/wayland-" + std::to_string(idx);
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;

        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        if (path.size() >= sizeof(addr.sun_path)) {
            close(fd);
            return false;
        }
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);

        if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
            int flags = fcntl(fd, F_GETFL, 0);
            if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            m_sockFd = fd;
            m_nextObjId = 4;
            m_seatId = 0;
            m_mgrId = 0;
            m_devId = 0;
            m_activeSourceId = 0;
            m_offerMimes.clear();
            m_sourceBytes.clear();
            m_rxBuf.clear();

            LOGI("ClipboardRelay connected to %s", path.c_str());

            // wl_display.get_registry(2) (opcode 1)
            std::vector<uint8_t> regBody;
            appendUint32(regBody, kRegistryId);
            sendPacket(makeMsg(kDisplayId, 1, regBody));

            // wl_display.sync(3) (opcode 0)
            std::vector<uint8_t> syncBody;
            appendUint32(syncBody, kSyncCallbackId);
            sendPacket(makeMsg(kDisplayId, 0, syncBody));
            return true;
        }
        close(fd);
    }
    return false;
}

void WaylandClipboardRelay::sendPacket(const std::vector<uint8_t>& buf, int fdToSend) {
    if (m_sockFd < 0 || buf.empty()) return;

    struct msghdr msg {};
    struct iovec iov { const_cast<uint8_t*>(buf.data()), buf.size() };
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    char cmsgBuf[CMSG_SPACE(sizeof(int))];
    if (fdToSend >= 0) {
        std::memset(cmsgBuf, 0, sizeof(cmsgBuf));
        msg.msg_control = cmsgBuf;
        msg.msg_controllen = sizeof(cmsgBuf);
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cmsg), &fdToSend, sizeof(int));
    }

    ssize_t sent = sendmsg(m_sockFd, &msg, MSG_NOSIGNAL);
    if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        LOGW("ClipboardRelay sendmsg failed: %s", strerror(errno));
    }
}

void WaylandClipboardRelay::sendBind(uint32_t name, const char* iface, uint32_t version, uint32_t newId) {
    std::vector<uint8_t> body;
    appendUint32(body, name);
    appendString(body, iface);
    appendUint32(body, version);
    appendUint32(body, newId);
    sendPacket(makeMsg(kRegistryId, 0, body)); // wl_registry.bind
}

void WaylandClipboardRelay::pushSelectionToCompositor(const std::string& mime, const std::vector<uint8_t>& data) {
    if (m_sockFd < 0 || m_mgrId == 0 || m_devId == 0 || data.empty()) {
        // TASK-064: liveness marker — should not happen once bound (callers gate on
        // m_devId); visible in logcat if it ever does.
        LOGW("ClipboardRelay: cannot push selection yet (sock=%d mgr=%u dev=%u bytes=%zu)",
             m_sockFd, m_mgrId, m_devId, data.size());
        return;
    }

    uint32_t srcId = m_nextObjId++;
    m_sourceBytes[srcId] = data;

    // zwlr_data_control_manager_v1.create_data_source(srcId) (opcode 0)
    std::vector<uint8_t> createBody;
    appendUint32(createBody, srcId);
    sendPacket(makeMsg(m_mgrId, 0, createBody));

    const bool isText = mime.rfind("text/", 0) == 0 || mime == "UTF8_STRING";
    if (isText) {
        const char* mimes[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
        for (const char* m : mimes) {
            std::vector<uint8_t> offerBody;
            appendString(offerBody, m);
            sendPacket(makeMsg(srcId, 0, offerBody)); // zwlr_data_control_source_v1.offer
        }
    } else {
        std::vector<uint8_t> offerBody;
        appendString(offerBody, mime);
        sendPacket(makeMsg(srcId, 0, offerBody));
    }

    // zwlr_data_control_device_v1.set_selection(srcId) (opcode 0)
    std::vector<uint8_t> selBody;
    appendUint32(selBody, srcId);
    sendPacket(makeMsg(m_devId, 0, selBody));
    m_activeSourceId = srcId;
    // TASK-064: THE host->guest delivery marker — the selection was actually pushed to
    // the compositor (wayland-1) over zwlr_data_control. Guest apps (kitty etc.) see
    // this selection at their next paste.
    LOGI("ClipboardRelay: selection pushed to compositor via zwlr_data_control (mime=%s, %zu bytes, srcId=%u)",
         mime.c_str(), data.size(), srcId);
}

void WaylandClipboardRelay::handleMessage(uint32_t objId, uint16_t opcode, const uint8_t* payload, size_t payloadLen) {
    size_t off = 0;

    if (objId == kRegistryId) {
        if (opcode == 0) { // global(name, interface, version)
            uint32_t name = 0, version = 0;
            std::string iface;
            if (!readUint32(payload, payloadLen, off, name)) return;
            if (!readString(payload, payloadLen, off, iface)) return;
            if (!readUint32(payload, payloadLen, off, version)) return;

            if (iface == "wl_seat" && m_seatId == 0) {
                m_seatId = m_nextObjId++;
                sendBind(name, "wl_seat", std::min(version, 5u), m_seatId);
            } else if (iface == "zwlr_data_control_manager_v1" && m_mgrId == 0) {
                m_mgrId = m_nextObjId++;
                sendBind(name, "zwlr_data_control_manager_v1", std::min(version, 2u), m_mgrId);
            }
        }
        return;
    }

    if (objId == kSyncCallbackId && opcode == 0) { // wl_callback.done
        if (m_seatId != 0 && m_mgrId != 0 && m_devId == 0) {
            m_devId = m_nextObjId++;
            std::vector<uint8_t> body;
            appendUint32(body, m_devId);
            appendUint32(body, m_seatId);
            sendPacket(makeMsg(m_mgrId, 1, body)); // zwlr_data_control_manager_v1.get_data_device
            LOGI("ClipboardRelay bound zwlr_data_control_device_v1 (devId=%u)", m_devId);

            bool hasPending = false;
            std::string pMime;
            std::vector<uint8_t> pBytes;
            {
                std::lock_guard<std::mutex> lock(m_pendingMutex);
                if (m_hasPendingHost) {
                    hasPending = true;
                    pMime = m_pendingMime;
                    pBytes = m_pendingBytes;
                    m_hasPendingHost = false;
                }
            }
            if (hasPending) {
                pushSelectionToCompositor(pMime, pBytes);
            }
        } else {
            LOGW("ClipboardRelay sync done: seat=%u mgr=%u (data_control unavailable?)", m_seatId, m_mgrId);
        }
        return;
    }

    if (m_devId != 0 && objId == m_devId) {
        if (opcode == 0) { // data_offer(new_id)
            uint32_t offerId = 0;
            if (readUint32(payload, payloadLen, off, offerId)) {
                m_offerMimes[offerId].clear();
            }
        } else if (opcode == 1) { // selection(offerId)
            uint32_t offerId = 0;
            if (!readUint32(payload, payloadLen, off, offerId)) return;
            if (offerId == 0) return;

            auto it = m_offerMimes.find(offerId);
            if (it == m_offerMimes.end()) {
                sendPacket(makeMsg(offerId, 1)); // destroy
                return;
            }
            const auto& mimes = it->second;
            const char* preferred[] = {"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};
            std::string chosenMime;
            for (const char* pref : preferred) {
                for (const auto& m : mimes) {
                    if (m == pref) { chosenMime = m; break; }
                }
                if (!chosenMime.empty()) break;
            }
            if (chosenMime.empty()) {
                for (const auto& m : mimes) {
                    if (m.rfind("text/", 0) == 0) { chosenMime = m; break; }
                }
            }

            if (chosenMime.empty()) {
                sendPacket(makeMsg(offerId, 1)); // destroy
                m_offerMimes.erase(it);
                return;
            }

            int pipeFds[2] = {-1, -1};
            if (pipe2(pipeFds, O_CLOEXEC) != 0) {
                sendPacket(makeMsg(offerId, 1));
                m_offerMimes.erase(it);
                return;
            }

            std::vector<uint8_t> recvBody;
            appendString(recvBody, chosenMime);
            sendPacket(makeMsg(offerId, 0, recvBody), pipeFds[1]); // zwlr_data_control_offer_v1.receive
            close(pipeFds[1]);

            sendPacket(makeMsg(offerId, 1)); // zwlr_data_control_offer_v1.destroy
            m_offerMimes.erase(it);

            int readFd = pipeFds[0];
            WaylandSurfaceServer* srv = m_server;
            std::thread([readFd, chosenMime, srv]() {
                std::vector<uint8_t> data;
                uint8_t buf[8192];
                struct pollfd pfd { readFd, POLLIN, 0 };
                constexpr size_t kMaxTextBytes = 1024u * 1024u;
                while (data.size() < kMaxTextBytes) {
                    int pr = poll(&pfd, 1, 2000);
                    if (pr <= 0) break;
                    ssize_t n = read(readFd, buf, std::min(sizeof(buf), kMaxTextBytes - data.size()));
                    if (n > 0) {
                        data.insert(data.end(), buf, buf + n);
                    } else {
                        break;
                    }
                }
                close(readFd);
                if (!data.empty() && srv != nullptr) {
                    srv->onGuestClipboardData(chosenMime, data);
                }
            }).detach();
        } else if (opcode == 2) { // finished()
            sendPacket(makeMsg(m_devId, 1)); // destroy
            disconnect();
        } else if (opcode == 3) { // primary_selection(offerId)
            uint32_t offerId = 0;
            if (readUint32(payload, payloadLen, off, offerId) && offerId != 0) {
                sendPacket(makeMsg(offerId, 1)); // destroy unused primary offer
                m_offerMimes.erase(offerId);
            }
        }
        return;
    }

    auto offerIt = m_offerMimes.find(objId);
    if (offerIt != m_offerMimes.end()) {
        if (opcode == 0) { // zwlr_data_control_offer_v1.offer(mime_type)
            std::string mime;
            if (readString(payload, payloadLen, off, mime) && !mime.empty()) {
                offerIt->second.push_back(mime);
            }
        }
        return;
    }

    auto srcIt = m_sourceBytes.find(objId);
    if (srcIt != m_sourceBytes.end()) {
        if (opcode == 0) { // zwlr_data_control_source_v1.send(mime_type, fd)
            std::string mime;
            (void)readString(payload, payloadLen, off, mime);
            int fd = -1;
            if (!m_rxFds.empty()) {
                fd = m_rxFds.front();
                m_rxFds.pop_front();
            }
            if (fd >= 0) {
                std::vector<uint8_t> bytes = srcIt->second;
                std::thread([fd, bytes = std::move(bytes)]() {
                    size_t written = 0;
                    while (written < bytes.size()) {
                        ssize_t n = write(fd, bytes.data() + written, bytes.size() - written);
                        if (n <= 0) {
                            if (n < 0 && errno == EINTR) continue;
                            break;
                        }
                        written += static_cast<size_t>(n);
                    }
                    close(fd);
                }).detach();
            }
        } else if (opcode == 1) { // zwlr_data_control_source_v1.cancelled()
            sendPacket(makeMsg(objId, 1)); // destroy
            m_sourceBytes.erase(srcIt);
            if (m_activeSourceId == objId) m_activeSourceId = 0;
        }
        return;
    }
}

void WaylandClipboardRelay::runLoop() {
    while (m_running.load()) {
        if (m_sockFd < 0) {
            if (!tryConnect()) {
                struct pollfd pfd { m_wakeReadFd, POLLIN, 0 };
                poll(&pfd, 1, 500);
                if (pfd.revents & POLLIN) {
                    uint8_t tmp[64];
                    while (read(m_wakeReadFd, tmp, sizeof(tmp)) > 0) {}
                }
                continue;
            }
        }

        struct pollfd pfds[2] = {
            { m_sockFd, POLLIN, 0 },
            { m_wakeReadFd, POLLIN, 0 }
        };
        int pr = poll(pfds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            disconnect();
            continue;
        }
        if (!m_running.load()) break;

        if (pfds[1].revents & POLLIN) {
            uint8_t tmp[64];
            while (read(m_wakeReadFd, tmp, sizeof(tmp)) > 0) {}
            if (m_devId != 0) {
                bool hasPending = false;
                std::string pMime;
                std::vector<uint8_t> pBytes;
                {
                    std::lock_guard<std::mutex> lock(m_pendingMutex);
                    if (m_hasPendingHost) {
                        hasPending = true;
                        pMime = m_pendingMime;
                        pBytes = m_pendingBytes;
                        m_hasPendingHost = false;
                    }
                }
                if (hasPending) {
                    pushSelectionToCompositor(pMime, pBytes);
                }
            }
        }

        if (pfds[0].revents & (POLLERR | POLLHUP)) {
            LOGI("ClipboardRelay compositor socket closed");
            disconnect();
            continue;
        }

        if (pfds[0].revents & POLLIN) {
            uint8_t buf[8192];
            char cmsgBuf[CMSG_SPACE(sizeof(int) * 8)];
            while (true) {
                struct iovec iov { buf, sizeof(buf) };
                struct msghdr msg {};
                msg.msg_iov = &iov;
                msg.msg_iovlen = 1;
                msg.msg_control = cmsgBuf;
                msg.msg_controllen = sizeof(cmsgBuf);

                ssize_t n = recvmsg(m_sockFd, &msg, MSG_CMSG_CLOEXEC);
                if (n > 0) {
                    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
                        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
                            size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                            const int* fds = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
                            for (size_t i = 0; i < count; ++i) {
                                m_rxFds.push_back(fds[i]);
                            }
                        }
                    }
                    m_rxBuf.insert(m_rxBuf.end(), buf, buf + n);
                } else if (n == 0) {
                    disconnect();
                    break;
                } else {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    disconnect();
                    break;
                }
            }

            size_t parsed = 0;
            while (m_sockFd >= 0 && parsed + 8 <= m_rxBuf.size()) {
                uint32_t objId = 0, sizeAndOp = 0;
                std::memcpy(&objId, m_rxBuf.data() + parsed, 4);
                std::memcpy(&sizeAndOp, m_rxBuf.data() + parsed + 4, 4);
                uint16_t opcode = static_cast<uint16_t>(sizeAndOp & 0xFFFFu);
                uint16_t msgSize = static_cast<uint16_t>(sizeAndOp >> 16);
                if (msgSize < 8) {
                    disconnect();
                    break;
                }
                if (parsed + msgSize > m_rxBuf.size()) break;

                handleMessage(objId, opcode, m_rxBuf.data() + parsed + 8, msgSize - 8);
                parsed += msgSize;
            }
            if (parsed > 0 && !m_rxBuf.empty()) {
                m_rxBuf.erase(m_rxBuf.begin(), m_rxBuf.begin() + parsed);
            }
        }
    }
}
