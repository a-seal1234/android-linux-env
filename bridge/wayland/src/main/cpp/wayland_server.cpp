#include "wayland_bridge_internal.h"

WaylandSurfaceServer::WaylandSurfaceServer()
    : m_running(false),
      m_serverFd(-1),
      m_nativeWindow(nullptr),
      m_width(3200),
      m_height(2136),
      m_scale(1.75f),
      m_activeClients(0),
      m_serial(1) {
    initGlobals();
}


WaylandSurfaceServer::~WaylandSurfaceServer() {
    stop();
}


bool WaylandSurfaceServer::start(const std::string& socketDir, int width, int height, float scale) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (m_running.load()) {
        LOGW("Wayland server already running");
        return true;
    }

    m_socketDir = socketDir;
    m_width = width > 0 ? width : 3200;
    m_height = height > 0 ? height : 2136;
    m_scale = scale > 0.1f ? scale : 1.75f;
    m_socketPath = socketDir + "/wayland-0";
    m_lockPath = m_socketPath + ".lock";

    m_lockFd = open(m_lockPath.c_str(), O_CREAT | O_CLOEXEC | O_RDWR, 0660);
    if (m_lockFd >= 0) {
        if (flock(m_lockFd, LOCK_EX | LOCK_NB) < 0) {
            LOGW("Could not acquire exclusive flock on %s: %s", m_lockPath.c_str(), strerror(errno));
        }
    }

    unlink(m_socketPath.c_str());

    m_serverFd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (m_serverFd < 0) {
        LOGE("Failed to create UNIX domain socket: %s", strerror(errno));
        return false;
    }

    struct sockaddr_un addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, m_socketPath.c_str(), sizeof(addr.sun_path) - 1);

    if (bind(m_serverFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        LOGE("Failed to bind socket %s: %s", m_socketPath.c_str(), strerror(errno));
        close(m_serverFd);
        m_serverFd = -1;
        return false;
    }

    chmod(m_socketPath.c_str(), 0770);

    if (listen(m_serverFd, 16) < 0) {
        LOGE("Failed to listen on socket %s: %s", m_socketPath.c_str(), strerror(errno));
        close(m_serverFd);
        unlink(m_socketPath.c_str());
        m_serverFd = -1;
        return false;
    }

    if (pipe2(m_flushSignalPipe, O_NONBLOCK | O_CLOEXEC) == 0) {
        m_flushSignalRead = m_flushSignalPipe[0];
        m_flushSignalWrite = m_flushSignalPipe[1];
    } else {
        LOGE("Frame pacing: flush signal pipe failed: %s", strerror(errno));
    }

    m_running.store(true);
    startAhbPoolServer();
    m_serverThread = std::thread(&WaylandSurfaceServer::eventLoop, this);
    m_pacingThread = std::thread(&WaylandSurfaceServer::pacingLoop, this);
    m_clipboardRelay.start(m_socketDir, this);

    LOGI("Wayland protocol server started on %s (%dx%d @ scale %.2f)",
         m_socketPath.c_str(), m_width, m_height, m_scale);
    return true;
}


void WaylandSurfaceServer::stop() {
    if (!m_running.exchange(false)) return;

    LOGI("Stopping Wayland surface server...");
    m_clipboardRelay.stop();
    stopAhbPoolServer();
    wakePacingThread();
    if (m_pacingThread.joinable()) {
        m_pacingThread.join();
    }
    if (m_pacingWakeRead >= 0) {
        close(m_pacingWakeRead);
        m_pacingWakeRead = -1;
    }
    if (m_pacingWakeWrite >= 0) {
        close(m_pacingWakeWrite);
        m_pacingWakeWrite = -1;
    }
    if (m_flushSignalRead >= 0) {
        close(m_flushSignalRead);
        m_flushSignalRead = -1;
    }
    if (m_flushSignalWrite >= 0) {
        close(m_flushSignalWrite);
        m_flushSignalWrite = -1;
    }
    if (m_serverFd >= 0) {
        shutdown(m_serverFd, SHUT_RDWR);
        close(m_serverFd);
        m_serverFd = -1;
    }

    if (m_serverThread.joinable()) {
        m_serverThread.join();
    }

    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    for (auto& pair : m_clients) {
        pair.second.cleanup();
    }
    m_clients.clear();
    m_activeClients.store(0);

    if (m_lockFd >= 0) {
        flock(m_lockFd, LOCK_UN);
        close(m_lockFd);
        m_lockFd = -1;
    }
    if (!m_lockPath.empty()) {
        unlink(m_lockPath.c_str());
        m_lockPath.clear();
    }

    if (!m_socketPath.empty()) {
        unlink(m_socketPath.c_str());
        m_socketPath.clear();
    }

    destroySurfaceControl();
    if (m_nativeWindow != nullptr) {
        ANativeWindow_release(m_nativeWindow);
        m_nativeWindow = nullptr;
    }

    LOGI("Wayland surface server stopped");
}


void WaylandSurfaceServer::setNativeWindow(ANativeWindow* window) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    // An EGLSurface is bound to one ANativeWindow. Replacing or clearing the
    // window while the presenter is live leaves it swapping into a dead buffer
    // queue (the "initializes and swaps but nothing appears" symptom), so the
    // presenter must be torn down before the window changes.
    destroySurfaceControl();
    destroyGlPresenter();
    if (m_nativeWindow != nullptr) {
        ANativeWindow_release(m_nativeWindow);
        m_nativeWindow = nullptr;
    }

    m_nativeWindow = window;
    if (m_nativeWindow != nullptr) {
        ANativeWindow_acquire(m_nativeWindow);
        ANativeWindow_setBuffersGeometry(m_nativeWindow, scaledWidth(), scaledHeight(),
                                         WINDOW_FORMAT_RGBA_8888);
        LOGI("Native window attached: %p (%dx%d, scale %.2f)", m_nativeWindow,
             scaledWidth(), scaledHeight(), m_renderScale.load());
    } else {
        LOGI("Native window detached");
    }
}


void WaylandSurfaceServer::resizeSurface(int width, int height) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    m_width = width;
    m_height = height;
    if (m_nativeWindow != nullptr) {
        // setBuffersGeometry() reallocates the BufferQueue behind a live
        // EGLSurface, invalidating its swapchain; rebuild the presenter against
        // the new geometry instead of presenting into the old buffers.
        destroyGlPresenter();
        m_windowShadow.clear();
        m_shadowWidth = m_shadowHeight = m_shadowStride = 0;
        m_cursorDrawnX = m_cursorDrawnY = -1;
        ANativeWindow_setBuffersGeometry(m_nativeWindow, scaledWidth(), scaledHeight(),
                                         WINDOW_FORMAT_RGBA_8888);
        LOGI("Surface resized to %dx%d (output %dx%d)", m_width, m_height,
             scaledWidth(), scaledHeight());
    }
}


void WaylandSurfaceServer::setRefreshRate(float hz) {
    if (hz < 1.0f || hz > 360.0f)
        return;
    m_refreshRateHz.store(hz);
    LOGI("Display refresh rate updated: %.2f Hz", hz);
}


    // Invoked from the Android main thread Choreographer (valid JNIEnv) via JNI.
    // The NDK AChoreographer callback cannot be used here: it dispatches into the
    // Java event loop and crashes from a non-attached native thread.
void WaylandSurfaceServer::onVsync(int64_t frameTimeNanos) {
    m_lastVsyncNs.store(frameTimeNanos);
    flushPointerMotion();
    static std::atomic<int> s_vsyncTicks{0};
    int tick = s_vsyncTicks.fetch_add(1);
    if (tick < 5 || tick % 300 == 0)
        LOGI("VSync tick #%d (frameTime=%lld ns)", tick, (long long) frameTimeNanos);

    // All Wayland protocol writes must stay on the event-loop thread: signal it
    // instead of sending wl_callback.done from another thread.
    signalEventLoop();
}


void WaylandSurfaceServer::queueFrameCallback(int clientFd, uint32_t callbackId) {
    {
        std::lock_guard<std::mutex> lock(m_pacingMutex);
        m_pendingFrameCallbacks.emplace_back(clientFd, callbackId);
    }
    wakePacingThread();
}


void WaylandSurfaceServer::wakePacingThread() {
    int fd = m_pacingWakeWrite;
    if (fd < 0)
        return;
    char byte = 1;
    ssize_t ignored = write(fd, &byte, 1);
    (void) ignored;
}


bool WaylandSurfaceServer::hasPendingFrameCallbacks() {
    std::lock_guard<std::mutex> lock(m_pacingMutex);
    return !m_pendingFrameCallbacks.empty();
}


void WaylandSurfaceServer::signalEventLoop() {
    int fd = m_flushSignalWrite;
    if (fd < 0)
        return;
    char byte = 1;
    ssize_t ignored = write(fd, &byte, 1);
    (void) ignored;
}


void WaylandSurfaceServer::flushFrameCallbacks(int64_t frameTimeNanos) {
    std::vector<std::pair<int, uint32_t>> pending;
    {
        std::lock_guard<std::mutex> lock(m_pacingMutex);
        pending.swap(m_pendingFrameCallbacks);
    }
    if (pending.empty())
        return;

    uint32_t timestampMs = frameTimeNanos > 0
        ? static_cast<uint32_t>(frameTimeNanos / 1000000LL)
        : nowMillis();
    LOGI("Flushing %zu frame callback(s) on event loop", pending.size());

    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    for (const auto& cb : pending) {
        if (m_clients.find(cb.first) == m_clients.end()) {
            LOGW("Frame callback %u dropped: client fd %d gone", cb.second, cb.first);
            continue;
        }
        WaylandMessageWriter done(cb.second, 0); // wl_callback.done
        done.putUint32(timestampMs);
        sendPacket(cb.first, done);
        LOGI("Frame callback %u -> fd %d (ts=%u)", cb.second, cb.first, timestampMs);
    }
}


void WaylandSurfaceServer::pacingLoop() {
    pthread_setname_np(pthread_self(), "alw-wayland-pacing");
    int wakeFds[2] = {-1, -1};
    if (pipe2(wakeFds, O_NONBLOCK | O_CLOEXEC) < 0) {
        LOGE("Frame pacing: pipe2 failed: %s", strerror(errno));
        return;
    }
    m_pacingWakeRead = wakeFds[0];
    m_pacingWakeWrite = wakeFds[1];

    ALooper* looper = ALooper_prepare(0);
    if (looper != nullptr)
        ALooper_addFd(looper, m_pacingWakeRead, PACING_WAKE_IDENT,
                      ALOOPER_EVENT_INPUT, nullptr, nullptr);

    LOGI("Frame pacing fallback thread started (%.1f Hz base rate)", m_refreshRateHz.load());

    auto lastFpsSample = std::chrono::steady_clock::now();
    uint64_t lastBlitCount = m_blitCounter.load();

    while (m_running.load()) {
        const auto fpsNow = std::chrono::steady_clock::now();
        const double fpsElapsed =
            std::chrono::duration<double>(fpsNow - lastFpsSample).count();
        if (fpsElapsed >= 1.0) {
            const uint64_t blits = m_blitCounter.load();
            m_actualFps.store(static_cast<float>((blits - lastBlitCount) / fpsElapsed));
            lastBlitCount = blits;
            lastFpsSample = fpsNow;
        }

        float hz = m_refreshRateHz.load();
        if (hz < 1.0f) hz = 60.0f;
        int frameIntervalMs = std::max(1, static_cast<int>(1000.0f / hz));

        int timeoutMs = 250;
        if (hasPendingFrameCallbacks()) {
            // 1x cadence: the previous 2x dead-man delay doubled pointer-to-photon
            // latency when the host VSync callbacks paused. ClaimNow (below) still
            // guarantees progress if only a timer tick arrives.
            timeoutMs = std::max(1, static_cast<int>(1000.0f / (hz > 1.0f ? hz : 60.0f)));
        }

        int ident = ALooper_pollOnce(timeoutMs, nullptr, nullptr, nullptr);
        if (ident == PACING_WAKE_IDENT) {
            char drain[128];
            while (read(m_pacingWakeRead, drain, sizeof(drain)) > 0) { }
        }
        if (!m_running.load())
            break;

        if (!hasPendingFrameCallbacks())
            continue;

        // Dead-man fallback: if the host Choreographer pauses (screen off, no
        // frames requested), still flush at the live refresh cadence.
        if (ident == ALOOPER_POLL_TIMEOUT)
            signalEventLoop();
    }
}


void WaylandSurfaceServer::initGlobals() {
    m_globals.clear();
    m_globals.push_back({1, "wl_compositor", 6});
    m_globals.push_back({2, "wl_subcompositor", 1});
    m_globals.push_back({3, "wl_shm", 1});
    m_globals.push_back({4, "xdg_wm_base", 6});
    m_globals.push_back({5, "zwp_tablet_manager_v2", 1});
    m_globals.push_back({6, "wl_seat", 9});
    m_globals.push_back({7, "wl_output", 4});
    m_globals.push_back({8, "wl_data_device_manager", 3});
    m_globals.push_back({9, "zxdg_decoration_manager_v1", 1});
    m_globals.push_back({10, "wp_single_pixel_buffer_manager_v1", 1});
    m_globals.push_back({11, "wp_viewporter", 1});
    m_globals.push_back({12, "zwp_pointer_constraints_v1", 1});
    // NOTE (TASK-023): KWin 6.8 and Aquamarine require zwp_linux_dmabuf_v1 (plus a DRM
    // render node) before they will use any compositing at all, so these optional globals
    // are not the cause of their refusal to start. wp_presentation is required by KWin's
    // nested backend; xdg_toplevel_icon_manager_v1 was bisected harmless and is kept.
    // NOTE (TASK-024): wp_presentation is deliberately NOT announced while the bridge
    // paces frames itself via AChoreographer: presentation-clock skew made Aquamarine
    // re-arm its frame timer in a busy loop. Re-enable once feedback timing is exact.
    // m_globals.push_back({13, "wp_presentation", 1});
    m_globals.push_back({14, "xdg_toplevel_icon_manager_v1", 1});
    m_globals.push_back({15, "zwp_keyboard_shortcuts_inhibit_manager_v1", 1});
    m_globals.push_back({16, "zwp_linux_dmabuf_v1", 4});
    // v2 = per-surface acquire/release fences (TASK-029 explicit sync).
    m_globals.push_back({17, "zwp_linux_explicit_synchronization_v1", 2});
}


uint32_t WaylandSurfaceServer::nextSerial() {
    return m_serial.fetch_add(1);
}


uint32_t WaylandSurfaceServer::nowMillis() const {
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}


ssize_t WaylandSurfaceServer::readClientWithFd(int fd, uint8_t* buf, size_t bufSize, int* outFd) {
    struct msghdr msg;
    std::memset(&msg, 0, sizeof(msg));
    struct iovec iov;
    iov.iov_base = buf;
    iov.iov_len = bufSize;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    char cmsgBuf[CMSG_SPACE(sizeof(int))];
    std::memset(cmsgBuf, 0, sizeof(cmsgBuf));
    msg.msg_control = cmsgBuf;
    msg.msg_controllen = sizeof(cmsgBuf);

    ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT);
    if (n > 0) {
        struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            *outFd = *reinterpret_cast<int*>(CMSG_DATA(cmsg));
        } else {
            *outFd = -1;
        }
    }
    return n;
}


    // Sends a complete Wayland message, retrying on EAGAIN. The client socket is
    // non-blocking; dropping a wl_callback.done/wl_buffer.release packet would
    // permanently stall the peer's render loop, so writability is polled briefly.
void WaylandSurfaceServer::sendPacket(int clientFd, const WaylandMessageWriter& writer) {
    if (clientFd < 0 || writer.data().empty())
        return;

    const uint8_t* data = writer.data().data();
    size_t remaining = writer.data().size();
    while (remaining > 0) {
        ssize_t written = send(clientFd, data, remaining, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (written > 0) {
            data += written;
            remaining -= static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = clientFd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 200) <= 0) {
                LOGW("Wayland send stalled (fd %d, %zu bytes dropped)", clientFd, remaining);
                return;
            }
            continue;
        }
        return; // EPIPE / EBADF: client is gone
    }
}


void WaylandSurfaceServer::sendPacketWithFd(int clientFd, const WaylandMessageWriter& writer, int fdToSend) {
    if (clientFd < 0 || writer.data().empty()) return;
    if (fdToSend < 0) {
        sendPacket(clientFd, writer);
        return;
    }

    struct msghdr msg;
    std::memset(&msg, 0, sizeof(msg));
    struct iovec iov;
    iov.iov_base = const_cast<uint8_t*>(writer.data().data());
    iov.iov_len = writer.data().size();
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    char cmsgBuf[CMSG_SPACE(sizeof(int))];
    std::memset(cmsgBuf, 0, sizeof(cmsgBuf));
    msg.msg_control = cmsgBuf;
    msg.msg_controllen = sizeof(cmsgBuf);

    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    *reinterpret_cast<int*>(CMSG_DATA(cmsg)) = fdToSend;

    sendmsg(clientFd, &msg, MSG_NOSIGNAL);
}


int WaylandSurfaceServer::createXkbKeymapFd(uint32_t* outSize) {
    const char* keymapStr =
        "xkb_keymap {\n"
        "    xkb_keycodes  { include \"evdev+aliases(qwerty)\" };\n"
        "    xkb_types     { include \"complete\" };\n"
        "    xkb_compat    { include \"complete\" };\n"
        "    xkb_symbols   { include \"pc+us+inet(evdev)\" };\n"
        "    xkb_geometry  { include \"pc(pc105)\" };\n"
        "};\n";
    size_t len = strlen(keymapStr) + 1;
    *outSize = static_cast<uint32_t>(len);

    int fd = -1;
#if defined(__NR_memfd_create)
    fd = static_cast<int>(syscall(__NR_memfd_create, "alw_xkb_keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING));
#endif
    if (fd < 0) {
        std::string tempPath = m_socketDir.empty() ? "/tmp" : m_socketDir;
        tempPath += "/.alw_keymap_XXXXXX";
        std::vector<char> pathBuf(tempPath.begin(), tempPath.end());
        pathBuf.push_back('\0');
        fd = mkstemp(pathBuf.data());
        if (fd >= 0) {
            unlink(pathBuf.data());
        }
    }
    if (fd >= 0) {
        if (ftruncate(fd, len) == 0) {
            void* ptr = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (ptr != MAP_FAILED) {
                memcpy(ptr, keymapStr, len);
                munmap(ptr, len);
            } else {
                pwrite(fd, keymapStr, len, 0);
            }
        }
    }
    return fd;
}


void WaylandSurfaceServer::eventLoop() {
    pthread_setname_np(pthread_self(), "alw-wayland-event");
    LOGI("Wayland server listener event loop started");
    std::vector<struct pollfd> pollFds;

    while (m_running.load()) {
        pollFds.clear();

        if (m_serverFd >= 0) {
            pollFds.push_back({m_serverFd, POLLIN, 0});
        }

        // Slot 1: frame-pacing signal (VSync tick / timer fallback).
        pollFds.push_back({m_flushSignalRead, POLLIN, 0});

        {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            for (const auto& pair : m_clients) {
                if (pair.first >= 0) {
                    pollFds.push_back({pair.first, POLLIN | POLLHUP | POLLERR, 0});
                }
            }
        }

        if (pollFds.empty()) {
            usleep(10000);
            continue;
        }

        int ret = poll(pollFds.data(), pollFds.size(), 100);
        if (ret <= 0) continue;

        // Check incoming connections
        if (pollFds[0].revents & POLLIN) {
            struct sockaddr_un clientAddr;
            socklen_t clientLen = sizeof(clientAddr);
            int clientFd = accept4(m_serverFd, reinterpret_cast<struct sockaddr*>(&clientAddr),
                                   &clientLen, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (clientFd >= 0) {
                std::lock_guard<std::recursive_mutex> lock(m_mutex);
                WaylandClient c;
                c.fd = clientFd;
                m_clients[clientFd] = c;
                m_activeClients.store(static_cast<int>(m_clients.size()));
                LOGI("New Wayland client connected (fd: %d, total: %d)",
                     clientFd, m_activeClients.load());
            }
        }

        if (pollFds.size() > 1 && (pollFds[1].revents & POLLIN)) {
            char drain[128];
            while (read(m_flushSignalRead, drain, sizeof(drain)) > 0) { }
            flushFrameCallbacks(m_lastVsyncNs.load());
        }

        // Check client data
        std::vector<int> deadFds;
        for (size_t i = 2; i < pollFds.size(); ++i) {
            const auto& pfd = pollFds[i];
            if (pfd.revents & (POLLHUP | POLLERR)) {
                deadFds.push_back(pfd.fd);
            } else if (pfd.revents & POLLIN) {
                uint8_t buffer[4096];
                int passedFd = -1;
                ssize_t n = readClientWithFd(pfd.fd, buffer, sizeof(buffer), &passedFd);
                if (n <= 0) {
                    deadFds.push_back(pfd.fd);
                } else {
                    std::lock_guard<std::recursive_mutex> lock(m_mutex);
                    auto it = m_clients.find(pfd.fd);
                    if (it != m_clients.end()) {
                        auto& client = it->second;
                        if (passedFd >= 0) {
                            if (client.pendingFd >= 0) close(client.pendingFd);
                            client.pendingFd = passedFd;
                        }

                        client.recvBuffer.insert(client.recvBuffer.end(), buffer, buffer + n);

                        // Parse complete protocol packets: header is 8 bytes
                        while (client.recvBuffer.size() >= 8) {
                            uint32_t objId = *reinterpret_cast<const uint32_t*>(&client.recvBuffer[0]);
                            uint16_t opcode = *reinterpret_cast<const uint16_t*>(&client.recvBuffer[4]);
                            uint16_t msgSize = *reinterpret_cast<const uint16_t*>(&client.recvBuffer[6]);

                            if (msgSize < 8 || client.recvBuffer.size() < msgSize) {
                                break;
                            }

                            const uint8_t* payload = client.recvBuffer.data() + 8;
                            size_t payloadLen = msgSize - 8;

                            LOGI("Dispatching Wayland msg: objId=%u, opcode=%u, msgSize=%u", objId, opcode, msgSize);
                            dispatchMessage(client, objId, opcode, payload, payloadLen);

                            client.recvBuffer.erase(client.recvBuffer.begin(),
                                                    client.recvBuffer.begin() + msgSize);
                        }
                    }
                }
            }
        }

        if (!deadFds.empty()) {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            for (int fd : deadFds) {
                auto it = m_clients.find(fd);
                if (it != m_clients.end()) {
                    // TASK-064: do not leave the server-side active data-source
                    // tracking pointing at a disconnected client — a stale fd/id
                    // would confuse the next set_selection (cancelled would be sent
                    // to a closed fd). Must run before cleanup() closes the fd.
                    if (m_activeDataSourceClientFd == fd) {
                        m_activeDataSourceClientFd = -1;
                        m_activeDataSourceId = 0;
                    }
                    it->second.cleanup();
                    m_clients.erase(it);
                }
            }
            m_activeClients.store(static_cast<int>(m_clients.size()));
            LOGI("Wayland client(s) disconnected, remaining active: %d", m_activeClients.load());
        }
    }

    LOGI("Wayland server listener event loop terminated");
}

