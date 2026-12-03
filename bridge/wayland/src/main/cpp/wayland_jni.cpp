#include "wayland_bridge_internal.h"

static std::unique_ptr<WaylandSurfaceServer> s_server;

WaylandSurfaceServer* getServer() {
    if (!s_server) {
        s_server = std::make_unique<WaylandSurfaceServer>();
    }
    return s_server.get();
}

// Creates a bound + listening AF_UNIX SOCK_STREAM socket for the rice host bridge
// (TASK-025). Android's public API cannot bind a filesystem sun_path.
static std::atomic<int> s_riceServerFd{-1};

extern "C" JNIEXPORT jint JNICALL
Java_com_alw_workstation_core_session_rice_RiceHostBridge_nativeCreateUnixServer(
    JNIEnv* env,
    jobject thiz,
    jstring path
) {
    (void) thiz;
    if (path == nullptr)
        return -EINVAL;

    const char* rawPath = env->GetStringUTFChars(path, nullptr);
    if (rawPath == nullptr)
        return -ENOMEM;

    struct sockaddr_un address;
    std::memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;

    int result;
    if (std::strlen(rawPath) >= sizeof(address.sun_path)) {
        result = -ENAMETOOLONG;
    } else {
        std::strncpy(address.sun_path, rawPath, sizeof(address.sun_path) - 1);
        unlink(rawPath);

        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            result = -errno;
        } else if (bind(fd, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) < 0) {
            result = -errno;
            close(fd);
        } else if (listen(fd, 8) < 0) {
            result = -errno;
            close(fd);
        } else {
            result = fd;
            s_riceServerFd.store(fd);
            LOGI("Rice host socket bound at %s (fd %d)", rawPath, fd);
        }
    }

    env->ReleaseStringUTFChars(path, rawPath);
    return result;
}

// --- Rice host bridge transport (TASK-025) ------------------------------
// Android's LocalServerSocket cannot reliably accept on a natively bound
// filesystem fd (ART crashes inside Linux_accept), so accept/read/write are
// done here and only plain fds cross the JNI boundary.
extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSetRenderScale(
    JNIEnv* env,
    jobject thiz,
    jfloat scale
) {
    (void) env;
    (void) thiz;
    getServer()->setRenderScale(static_cast<float>(scale));
}

extern "C" JNIEXPORT jfloat JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeGetRenderScale(
    JNIEnv* env,
    jobject thiz
) {
    (void) env;
    (void) thiz;
    return getServer()->getRenderScale();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeOnVsync(
    JNIEnv* env,
    jobject thiz,
    jlong frameTimeNanos
) {
    (void) env;
    (void) thiz;
    getServer()->onVsync(static_cast<int64_t>(frameTimeNanos));
}

extern "C" JNIEXPORT jfloat JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeGetActualFps(
    JNIEnv* env,
    jobject thiz
) {
    (void) env;
    (void) thiz;
    return getServer()->getActualFps();
}

extern "C" JNIEXPORT jint JNICALL
Java_com_alw_workstation_core_session_rice_RiceHostBridge_nativeAccept(
    JNIEnv* env,
    jobject thiz
) {
    (void) env;
    (void) thiz;
    int server = s_riceServerFd.load();
    if (server < 0)
        return -EBADF;
    int client = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
    if (client < 0)
        return -errno;
    return client;
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_alw_workstation_core_session_rice_RiceHostBridge_nativeReadLine(
    JNIEnv* env,
    jobject thiz,
    jint fd
) {
    (void) thiz;
    std::string line;
    line.reserve(256);
    char ch = 0;
    while (line.size() < 4096) {
        ssize_t n = read(fd, &ch, 1);
        if (n <= 0)
            break;
        if (ch == '\n')
            break;
        line.push_back(ch);
    }
    jbyteArray result = env->NewByteArray(static_cast<jsize>(line.size()));
    if (result != nullptr && !line.empty())
        env->SetByteArrayRegion(result, 0, static_cast<jsize>(line.size()),
                                reinterpret_cast<const jbyte*>(line.data()));
    return result;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_alw_workstation_core_session_rice_RiceHostBridge_nativeWriteFd(
    JNIEnv* env,
    jobject thiz,
    jint fd,
    jbyteArray data
) {
    (void) thiz;
    if (data == nullptr)
        return -EINVAL;
    const jsize len = env->GetArrayLength(data);
    std::vector<jbyte> buffer(static_cast<size_t>(len));
    env->GetByteArrayRegion(data, 0, len, buffer.data());
    size_t written = 0;
    while (written < buffer.size()) {
        ssize_t n = send(fd, buffer.data() + written, buffer.size() - written, MSG_NOSIGNAL);
        if (n <= 0)
            return -errno;
        written += static_cast<size_t>(n);
    }
    return static_cast<jint>(written);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_core_session_rice_RiceHostBridge_nativeCloseFd(
    JNIEnv* env,
    jobject thiz,
    jint fd
) {
    (void) env;
    (void) thiz;
    if (fd >= 0)
        close(fd);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeInitServer(
    JNIEnv* env,
    jobject thiz,
    jstring socketDir,
    jint width,
    jint height,
    jfloat scale
) {
    if (socketDir == nullptr) return JNI_FALSE;
    const char* dir = env->GetStringUTFChars(socketDir, nullptr);
    std::string dirStr(dir);
    env->ReleaseStringUTFChars(socketDir, dir);

    return getServer()->start(dirStr, width, height, scale) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSetSurface(
    JNIEnv* env,
    jobject thiz,
    jobject surface
) {
    if (surface != nullptr) {
        ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
        getServer()->setNativeWindow(window);
        if (window != nullptr) {
            ANativeWindow_release(window);
        }
    } else {
        getServer()->setNativeWindow(nullptr);
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSetRefreshRate(
    JNIEnv* env,
    jobject thiz,
    jfloat hz
) {
    (void) env;
    (void) thiz;
    getServer()->setRefreshRate(hz);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeResizeSurface(
    JNIEnv* env,
    jobject thiz,
    jint width,
    jint height
) {
    getServer()->resizeSurface(width, height);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeIsRunning(
    JNIEnv* env,
    jobject thiz
) {
    return getServer()->isRunning() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeGetActiveClients(
    JNIEnv* env,
    jobject thiz
) {
    return getServer()->getActiveClientsCount();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeIsTabletV2Supported(
    JNIEnv* env,
    jobject thiz
) {
    return getServer()->isTabletV2Supported() ? JNI_TRUE : JNI_FALSE;
}

// Tablet-v2 Stylus JNI endpoints
extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTabletProximity(
    JNIEnv* env,
    jobject thiz,
    jint toolType,
    jboolean inProximity
) {
    getServer()->sendTabletProximity(toolType, inProximity == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTabletMotion(
    JNIEnv* env,
    jobject thiz,
    jfloat x,
    jfloat y,
    jint pressure,
    jfloat tiltXDeg,
    jfloat tiltYDeg,
    jfloat distance,
    jfloat rotationDeg
) {
    getServer()->sendTabletMotion(x, y, static_cast<uint32_t>(pressure),
                                 tiltXDeg, tiltYDeg, distance, rotationDeg);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTabletButton(
    JNIEnv* env,
    jobject thiz,
    jint buttonCode,
    jboolean isDown
) {
    getServer()->sendTabletButton(static_cast<uint32_t>(buttonCode), isDown == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTabletDown(
    JNIEnv* env,
    jobject thiz,
    jfloat x,
    jfloat y,
    jint pressure
) {
    getServer()->sendTabletDown(x, y, static_cast<uint32_t>(pressure));
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTabletUp(
    JNIEnv* env,
    jobject thiz
) {
    getServer()->sendTabletUp();
}

// Pointer & Keyboard JNI endpoints
extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendPointerMotion(
    JNIEnv* env,
    jobject thiz,
    jfloat dx,
    jfloat dy
) {
    getServer()->sendPointerMotion(dx, dy);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendPointerAbsolute(
    JNIEnv* env,
    jobject thiz,
    jfloat x,
    jfloat y
) {
    getServer()->sendPointerAbsolute(x, y);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeFlushPointerMotion(
    JNIEnv* env,
    jobject thiz
) {
    getServer()->flushPointerMotion();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendPointerButton(
    JNIEnv* env,
    jobject thiz,
    jint buttonCode,
    jboolean isDown
) {
    getServer()->sendPointerButton(static_cast<uint32_t>(buttonCode), isDown == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendPointerAxis(
    JNIEnv* env,
    jobject thiz,
    jint axis,
    jfloat value
) {
    getServer()->sendPointerAxis(axis, value);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendKeyEvent(
    JNIEnv* env,
    jobject thiz,
    jint scanCode,
    jboolean isDown,
    jint metaState
) {
    getServer()->sendKeyEvent(scanCode, isDown == JNI_TRUE,
                              static_cast<uint32_t>(metaState));
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeClearKeyboardModifiers(
    JNIEnv* env,
    jobject thiz
) {
    getServer()->clearKeyboardModifiers();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSendTouchEvent(
    JNIEnv* env,
    jobject thiz,
    jint action,
    jint touchId,
    jfloat x,
    jfloat y
) {
    getServer()->sendTouchEvent(action, touchId, x, y);
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeStopServer(
    JNIEnv* env,
    jobject thiz
) {
    getServer()->stop();
}

extern "C" JNIEXPORT void JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativeSetHostClipboard(
    JNIEnv* env,
    jobject thiz,
    jstring mime,
    jbyteArray data
) {
    if (!mime || !data) return;
    const char* mimeChars = env->GetStringUTFChars(mime, nullptr);
    std::string mimeStr = mimeChars ? mimeChars : "";
    if (mimeChars) env->ReleaseStringUTFChars(mime, mimeChars);

    jsize len = env->GetArrayLength(data);
    std::vector<uint8_t> bytes(static_cast<size_t>(std::max(0, len)));
    if (len > 0) {
        env->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(bytes.data()));
    }
    getServer()->setHostClipboard(mimeStr, bytes);
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_alw_workstation_bridge_wayland_WaylandServerManager_nativePollGuestClipboard(
    JNIEnv* env,
    jobject thiz
) {
    std::string mime;
    std::vector<uint8_t> bytes;
    if (!getServer()->pollGuestClipboard(mime, bytes)) {
        return nullptr;
    }
    if (mime.rfind("text/", 0) != 0 && mime != "UTF8_STRING") {
        return nullptr;
    }
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(bytes.size()));
    if (arr && !bytes.empty()) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(bytes.size()),
                                reinterpret_cast<const jbyte*>(bytes.data()));
    }
    return arr;
}
