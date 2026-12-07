#pragma once

#include <jni.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_window.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

// ES3-only enums: the ES2 headers do not declare them, but the values are stable
// and only meaningful once a GLES3 context is current.
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef EGL_OPENGL_ES3_BIT
#define EGL_OPENGL_ES3_BIT 0x0040
#endif
// EGL_EXT_image_dma_buf_import: import the guest's dma-buf fd directly, with an
// explicit pitch. This avoids HyperOS gralloc entirely (which rejects our
// PRoot-emulated native_handle) and handles the 64-byte-padded guest stride.
#ifndef EGL_LINUX_DMA_BUF_EXT
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT 0x3274
#endif
#include <android/native_window_jni.h>
#include <android/hardware_buffer.h>
#include <android/surface_control.h>
#include <sys/system_properties.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <linux/dma-buf.h>
#include <time.h>
#include <dlfcn.h>

/* DRM fourcc codes used by zwp_linux_dmabuf_v1 format negotiation */
#define DRM_FORMAT_ARGB8888 0x34325241u
#define DRM_FORMAT_XRGB8888 0x34325258u
#define DRM_FORMAT_MOD_LINEAR 0x0000000000000000ull
/* Legacy "unspecified/implicit" modifier: accepted on import for v1-era clients,
 * never advertised by the bridge. */
#define DRM_FORMAT_MOD_INVALID 0x00ffffffffffffffull
/* Android virtual render node advertised as the linux-dmabuf main device */
#define ALW_VIRTUAL_DRM_DEV makedev(226, 128)

/* EGL_ANDROID_native_fence_sync: turns the queued GL work into a dma-fence fd that
 * zwp_linux_buffer_release_v1 can hand back to the client (explicit sync). */
#ifndef EGL_SYNC_NATIVE_FENCE_ANDROID
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3140
#endif

/* DMA_BUF_IOCTL_EXPORT_SYNC_FILE: the implicit write fence of a dma-buf, used when a
 * client does not bind zwp_linux_explicit_synchronization_v1. */
#ifndef DMA_BUF_IOCTL_EXPORT_SYNC_FILE
struct dma_buf_export_sync_file {
    uint32_t flags;
    int32_t fd;
};
#define DMA_BUF_IOCTL_EXPORT_SYNC_FILE \
    _IOWR(DMA_BUF_BASE, 2, struct dma_buf_export_sync_file)
#endif

#ifndef __NR_memfd_create
#define __NR_memfd_create 279
#endif
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <pthread.h>
#include <atomic>
#include <mutex>
#include <cstring>
#include <memory>
#include <algorithm>
#include <chrono>

#include "wayland_clipboard_relay.h"

#define TAG "ALW::WaylandBridgeNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)


inline int32_t wl_fixed_from_double(double d) {
    return static_cast<int32_t>(d * 256.0);
}

inline double wl_fixed_to_double(int32_t f) {
    return static_cast<double>(f) / 256.0;
}

// Serialization helper for outgoing Wayland protocol events
class WaylandMessageWriter {
public:
    WaylandMessageWriter(uint32_t objectId, uint16_t opcode) {
        m_buf.resize(8);
        *reinterpret_cast<uint32_t*>(&m_buf[0]) = objectId;
        *reinterpret_cast<uint16_t*>(&m_buf[4]) = opcode;
        *reinterpret_cast<uint16_t*>(&m_buf[6]) = 8;
    }

    void putUint32(uint32_t val) {
        size_t offset = m_buf.size();
        m_buf.resize(offset + 4);
        *reinterpret_cast<uint32_t*>(&m_buf[offset]) = val;
        updateSize();
    }

    void putInt32(int32_t val) {
        size_t offset = m_buf.size();
        m_buf.resize(offset + 4);
        *reinterpret_cast<int32_t*>(&m_buf[offset]) = val;
        updateSize();
    }

    void putFixed(int32_t fixed) {
        putInt32(fixed);
    }

    void putString(const std::string& str) {
        uint32_t lenWithNull = static_cast<uint32_t>(str.length() + 1);
        putUint32(lenWithNull);
        size_t padded = (lenWithNull + 3) & ~3;
        size_t offset = m_buf.size();
        m_buf.resize(offset + padded, 0);
        std::memcpy(&m_buf[offset], str.c_str(), str.length());
        updateSize();
    }

    void putArray(const void* data, size_t size) {
        putUint32(static_cast<uint32_t>(size));
        if (size > 0 && data != nullptr) {
            size_t padded = (size + 3) & ~3;
            size_t offset = m_buf.size();
            m_buf.resize(offset + padded, 0);
            std::memcpy(&m_buf[offset], data, size);
            updateSize();
        }
    }

    const std::vector<uint8_t>& data() const { return m_buf; }

private:
    void updateSize() {
        *reinterpret_cast<uint16_t*>(&m_buf[6]) = static_cast<uint16_t>(m_buf.size());
    }
    std::vector<uint8_t> m_buf;
};

// Deserialization helper for incoming Wayland protocol requests
class WaylandMessageReader {
public:
    WaylandMessageReader(const uint8_t* data, size_t size)
        : m_data(data), m_size(size), m_offset(0) {}

    bool hasRemaining(size_t bytes) const {
        return m_offset + bytes <= m_size;
    }

    uint32_t readUint32() {
        if (!hasRemaining(4)) return 0;
        uint32_t val = *reinterpret_cast<const uint32_t*>(&m_data[m_offset]);
        m_offset += 4;
        return val;
    }

    int32_t readInt32() {
        if (!hasRemaining(4)) return 0;
        int32_t val = *reinterpret_cast<const int32_t*>(&m_data[m_offset]);
        m_offset += 4;
        return val;
    }

    std::string readString() {
        uint32_t len = readUint32();
        if (len == 0 || !hasRemaining(len)) return "";
        size_t padded = (len + 3) & ~3;
        if (!hasRemaining(padded)) return "";
        std::string str(reinterpret_cast<const char*>(&m_data[m_offset]), len > 0 ? len - 1 : 0);
        m_offset += padded;
        return str;
    }

    size_t offset() const { return m_offset; }
    size_t size() const { return m_size; }

private:
    const uint8_t* m_data;
    size_t m_size;
    size_t m_offset;
};

struct WaylandGlobal {
    uint32_t name;
    std::string interface;
    uint32_t version;
};

struct ShmPoolStorage {
    int fd = -1;
    int32_t size = 0;
    uint8_t* mappedData = nullptr;
    std::vector<uint8_t> localData;

    ~ShmPoolStorage() {
        if (mappedData != nullptr && mappedData != localData.data() && size > 0) {
            munmap(mappedData, size);
            mappedData = nullptr;
        }
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
    }
};

struct ShmPool {
    uint32_t poolId = 0;
    std::shared_ptr<ShmPoolStorage> storage;
};

struct ShmBuffer {
    uint32_t bufferId = 0;
    std::shared_ptr<ShmPoolStorage> storage;
    int32_t offset = 0;
    int32_t width = 0;
    int32_t height = 0;
    int32_t stride = 0;
    uint32_t format = 0;
};

/* One plane of a client-provided DMA-BUF (zwp_linux_buffer_params_v1.add) */
struct DmabufPlane {
    int fd = -1;
    uint32_t planeIdx = 0;
    uint32_t offset = 0;
    uint32_t stride = 0;
    uint64_t modifier = 0;
};

/* Imported DMA-BUF backed wl_buffer (zwp_linux_dmabuf_v1 v4) */
struct DmabufBuffer {
    uint32_t bufferId = 0;
    int32_t width = 0;
    int32_t height = 0;
    uint32_t format = 0;
    uint32_t flags = 0;
    std::vector<DmabufPlane> planes;

    ~DmabufBuffer() {
        for (auto& plane : planes) {
            if (plane.fd >= 0) {
                close(plane.fd);
                plane.fd = -1;
            }
        }
    }
};

/* Accumulating params object between add() and create_immediate()/create() */
struct DmabufParams {
    uint32_t id = 0;
    std::vector<DmabufPlane> planes;
};

struct DmabufFeedback {
    uint32_t id = 0;
};

struct ClientSurface {
    uint32_t surfaceId;
    uint32_t attachedBufferId = 0;
    // TASK-029: zwp_linux_explicit_synchronization_v1 state. The acquire fence is
    // waited on before the buffer is read, and each get_release() object is answered
    // with a release fence instead of a plain wl_buffer.release.
    uint32_t syncId = 0;
    int acquireFenceFd = -1;
    std::vector<uint32_t> bufferReleaseIds;
    std::vector<uint32_t> frameCallbacks;
    std::vector<uint32_t> presentationFeedbacks;
    bool isCursor = false;
    bool isXdgSurface = false;
    bool enteredOutput = false;
    // TASK-035: map/unmap/resize transitions force a clean full-frame upload.
    bool mapped = false;
    int32_t lastBufWidth = 0;
    int32_t lastBufHeight = 0;
};

struct XdgPositioner {
    uint32_t id = 0;
};

struct XdgToplevel {
    uint32_t id = 0;
    uint32_t surfaceId = 0;
    std::string title;
    std::string appId;
    bool configured = false;
};

struct XdgPopup {
    uint32_t id = 0;
    uint32_t surfaceId = 0;
};

struct XdgSurface {
    uint32_t id = 0;
    uint32_t surfaceId = 0;
    uint32_t toplevelId = 0;
    uint32_t popupId = 0;
    bool configured = false;
    uint32_t lastConfigureSerial = 0;
};

struct Subsurface {
    uint32_t id = 0;
    uint32_t surfaceId = 0;
    uint32_t parentId = 0;
};

struct ToplevelDecoration {
    uint32_t id = 0;
    uint32_t toplevelId = 0;
    uint32_t mode = 1; // 1 = client-side
};

struct WaylandClient {
    int fd = -1;
    uint32_t registryId = 0;
    uint32_t shmId = 0;
    uint32_t seatId = 0;
    uint32_t outputId = 0;
    uint32_t compositorId = 0;
    uint32_t subcompositorId = 0;
    uint32_t xdgWmBaseId = 0;
    uint32_t pointerId = 0;
    uint32_t keyboardId = 0;
    uint32_t touchId = 0;
    uint32_t tabletManagerId = 0;
    uint32_t decorationManagerId = 0;
    uint32_t dataDeviceManagerId = 0;
    uint32_t singlePixelBufferManagerId = 0;
    uint32_t viewporterId = 0;
    uint32_t pointerConstraintsId = 0;
    uint32_t presentationId = 0;
    uint32_t toplevelIconManagerId = 0;
    uint32_t shortcutsInhibitManagerId = 0;
    uint32_t dmabufId = 0;
    uint32_t explicitSyncManagerId = 0;

    uint32_t activeSurfaceId = 0;
    bool pointerEntered = false;
    bool keyboardEntered = false;
    int lastSentModifiers = -1;

    std::vector<uint8_t> recvBuffer;
    int pendingFd = -1;

    std::unordered_map<uint32_t, ShmPool> shmPools;
    std::unordered_map<uint32_t, ShmBuffer> buffers;
    std::unordered_map<uint32_t, std::shared_ptr<DmabufBuffer>> dmabufBuffers;
    std::unordered_map<uint32_t, DmabufParams> dmabufParams;
    std::unordered_set<uint32_t> dmabufFeedbacks;
    // zwp_linux_surface_synchronization_v1 id -> wl_surface id
    std::unordered_map<uint32_t, uint32_t> surfaceSynchronizations;
    std::unordered_map<uint32_t, ClientSurface> surfaces;
    std::unordered_map<uint32_t, XdgPositioner> xdgPositioners;
    std::unordered_map<uint32_t, XdgSurface> xdgSurfaces;
    std::unordered_map<uint32_t, XdgToplevel> xdgToplevels;
    std::unordered_map<uint32_t, XdgPopup> xdgPopups;
    std::unordered_map<uint32_t, Subsurface> subsurfaces;
    std::unordered_map<uint32_t, ToplevelDecoration> decorations;
    std::unordered_set<uint32_t> viewports;
    std::unordered_set<uint32_t> lockedPointers;
    std::unordered_set<uint32_t> confinedPointers;
    std::unordered_set<uint32_t> dataSources;
    std::unordered_set<uint32_t> dataDevices;
    std::unordered_map<uint32_t, std::vector<std::string>> dataSourceMimes;
    std::unordered_set<uint32_t> dataOffers;

    void cleanup() {
        activeSurfaceId = 0;
        pointerEntered = false;
        keyboardEntered = false;
        singlePixelBufferManagerId = 0;
        viewporterId = 0;
        pointerConstraintsId = 0;
        presentationId = 0;
        toplevelIconManagerId = 0;
        shortcutsInhibitManagerId = 0;
        dmabufId = 0;
        explicitSyncManagerId = 0;
        for (auto& pair : surfaces) {
            if (pair.second.acquireFenceFd >= 0) {
                close(pair.second.acquireFenceFd);
                pair.second.acquireFenceFd = -1;
            }
        }
        surfaceSynchronizations.clear();
        shmPools.clear();
        buffers.clear();
        dmabufBuffers.clear();
        dmabufParams.clear();
        dmabufFeedbacks.clear();
        surfaces.clear();
        xdgPositioners.clear();
        xdgSurfaces.clear();
        xdgToplevels.clear();
        xdgPopups.clear();
        subsurfaces.clear();
        decorations.clear();
        viewports.clear();
        lockedPointers.clear();
        confinedPointers.clear();
        dataSources.clear();
        dataDevices.clear();
        dataSourceMimes.clear();
        dataOffers.clear();
        if (pendingFd >= 0) {
            close(pendingFd);
            pendingFd = -1;
        }
        if (fd >= 0) {
            close(fd);
            fd = -1;
        }
    }
};

struct TabletToolState {
    int toolType = 1;
    bool inProximity = false;
    int32_t x_fixed = 0;
    int32_t y_fixed = 0;
    uint32_t pressure = 0;
    int32_t distance_fixed = 0;
    int32_t tilt_x_fixed = 0;
    int32_t tilt_y_fixed = 0;
    int32_t rotation_fixed = 0;
    bool isDown = false;
    uint32_t buttonMask = 0;
};

struct PointerState {
    float x = 0.0f;
    float y = 0.0f;
    int32_t dx_fixed = 0;
    int32_t dy_fixed = 0;
    uint32_t buttonMask = 0;
};


class WaylandSurfaceServer {
public:
    WaylandSurfaceServer();

    ~WaylandSurfaceServer();

    bool start(const std::string& socketDir, int width, int height, float scale);

    void stop();

    void setNativeWindow(ANativeWindow* window);

    void resizeSurface(int width, int height);

    void setRefreshRate(float hz);

    float getRefreshRate() const { return m_refreshRateHz.load(); }

    void destroyGlPresenter();

    static GLuint compileShader(GLenum type, const char* source);

    bool ensureGlPresenter();

    // Uploads the guest frame as a texture and draws a fullscreen quad on Adreno.
    bool presentWithGl(const uint8_t* src, int width, int height, int stride, uint32_t format);

    // --- Zero-copy DMA-BUF presentation (TASK-029) -------------------------
    //
    // Resolves the EGL/GLES entry points needed to wrap a guest dma-buf as an
    // AHardwareBuffer, turn it into an EGLImage and sample it directly as a texture,
    // so a Turnip/Zink guest frame reaches the Adreno 825 without any CPU pixel copy.
    // All of it is probed once per session; when anything is missing the caller keeps
    // the proven mmap/CPU path.
    struct DmabufImportProbe {
        PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC getNativeClientBuffer = nullptr;
        PFNEGLCREATEIMAGEKHRPROC createImage = nullptr;
        PFNEGLDESTROYIMAGEKHRPROC destroyImage = nullptr;
        PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTargetTexture = nullptr;
        /** EGL_EXT_image_dma_buf_import: direct fd import, no gralloc involvement. */
        bool eglImageDmaBuf = false;
        bool ok = false;
        bool probed = false;
    };

    DmabufImportProbe& dmabufImportProbe();

    // Draws an imported texture with the shared quad pipeline and presents it.
    bool presentImportedTexture(GLuint texture, int width, int height);

    // Attempts zero-copy via EGL_EXT_image_dma_buf_import: the plane fd is imported
    // straight into an EGLImage with an explicit pitch, so padded guest strides are
    // fine and HyperOS gralloc is not involved at all. Returns false to fall back.
    bool presentDmabufViaEglImage(const DmabufBuffer& buffer, const DmabufPlane& plane);

    // Attempts the zero-copy path for one plane. Returns false to let the caller fall
    // back to the CPU copy; never fatal, because HyperOS gralloc can reject the import.
    bool presentDmabufZeroCopy(const DmabufBuffer& buffer, const DmabufPlane& plane);

    float getRenderScale() const { return m_renderScale.load(); }
    float getActualFps() const { return m_actualFps.load(); }

    static int align2(int value) { return (value + 1) & ~1; }

    int scaledWidth() const;
    int scaledHeight() const;

    // Re-emits wl_output.mode and re-configures every xdg_toplevel so the guest
    // compositor rebuilds its swapchain at the new size without restarting.
    void broadcastOutputResizeLocked(int width, int height);

    void setRenderScale(float scale);

    bool isRunning() const { return m_running.load(); }
    int getActiveClientsCount() const { return m_activeClients.load(); }

    bool isTabletV2Supported() const;

    void resizeWindowShadow(int width, int height, int stride);

    static inline uint32_t blendPremultiplied(uint32_t src, uint32_t dst);

    // Restores one rectangle of the window buffer from the clean shadow frame.
    void restoreRectFromShadow(uint8_t* dst, int dstStride, int x, int y, int w, int h);

    void drawCursorOverlay();

    void captureCursorImage(const ShmBuffer& buffer);

    // Cursor surfaces may arrive as dma-buf (Hyprland's hardware-cursor path) rather
    // than wl_shm; mmap the plane and convert it into the overlay sprite.
    void captureCursorFromDmabuf(const std::shared_ptr<DmabufBuffer>& buffer);

    // Direct pixel blit to ANativeWindow buffer with format-aware color channel mapping & aspect scaling
    void blitBufferToWindow(const uint8_t* src, int srcWidth, int srcHeight, int srcStride, uint32_t format = 0);

    // --- Tablet-v2 Stylus Dispatchers ---
    void sendTabletProximity(int toolType, bool inProximity);

    void sendTabletMotion(float x, float y, uint32_t pressure,
                          float tiltXDeg, float tiltYDeg,
                          float distance, float rotationDeg);

    void sendTabletButton(uint32_t buttonCode, bool isDown);

    void sendTabletDown(float x, float y, uint32_t pressure);

    void sendTabletUp();

    // --- Pointer & Keyboard Dispatchers ---
    void dispatchPointerMotionInternal();

    void flushPointerMotion();

    void sendPointerAbsolute(float x, float y);

    void sendPointerMotion(float dx, float dy);

    void sendPointerButton(uint32_t buttonCode, bool isDown);

    void sendPointerAxis(int axis, float value);

    // Android meta-state bits -> XKB mods_depressed bits.
    // META_SHIFT_ON=1, META_ALT_ON=2, META_CTRL_ON=0x1000, META_META_ON=0x10000.
    static uint32_t modsFromMetaState(uint32_t metaState);

    void sendKeyEvent(int scanCode, bool isDown, uint32_t metaState = 0);

    // TASK-027: release every tracked depressed modifier (session focus loss /
    // stop) so no Shift 0x1 / Ctrl 0x4 / Alt 0x8 / Super 0x40 bit lingers in the
    // guest. CapsLock locked state is preserved; the change-deduped broadcast is
    // reused so clients only see one modifiers event.
    void clearKeyboardModifiers();

    void sendTouchEvent(int action, int touchId, float x, float y);

    // TASK-031: Bi-directional clipboard (wl_data_device <-> Android ClipboardManager)
    void setHostClipboard(const std::string& mime, const std::vector<uint8_t>& data);
    void onGuestClipboardData(const std::string& mime, const std::vector<uint8_t>& data);
    bool pollGuestClipboard(std::string& outMime, std::vector<uint8_t>& outData);
    void broadcastClipboardOfferLocked(int excludeClientFd = -1);

    // Invoked from the Android main thread Choreographer (valid JNIEnv) via JNI.
    // The NDK AChoreographer callback cannot be used here: it dispatches into the
    // Java event loop and crashes from a non-attached native thread.
    void onVsync(int64_t frameTimeNanos);
private:
    // --- VSync frame pacing -------------------------------------------------
    // wl_callback.done must be paced to the host display. Replying synchronously
    // inside wl_surface.commit makes nested compositors (Aquamarine/Hyprland)
    // re-arm their timerfd in a 0 ms busy loop; instead the callbacks are queued
    // and flushed from the Android Choreographer VSync callback (60-144 Hz,
    // whatever HyperOS is currently running) with a refresh-rate timer fallback.
    static constexpr int PACING_WAKE_IDENT = 0x414c57;

    void queueFrameCallback(int clientFd, uint32_t callbackId);

    void wakePacingThread();

    bool hasPendingFrameCallbacks();

    void signalEventLoop();

    void flushFrameCallbacks(int64_t frameTimeNanos);

    void pacingLoop();

    void initGlobals();

    uint32_t nextSerial();

    uint32_t nowMillis() const;

    ssize_t readClientWithFd(int fd, uint8_t* buf, size_t bufSize, int* outFd);

    // Sends a complete Wayland message, retrying on EAGAIN. The client socket is
    // non-blocking; dropping a wl_callback.done/wl_buffer.release packet would
    // permanently stall the peer's render loop, so writability is polled briefly.
    void sendPacket(int clientFd, const WaylandMessageWriter& writer);

    void sendPacketWithFd(int clientFd, const WaylandMessageWriter& writer, int fdToSend);

    int createXkbKeymapFd(uint32_t* outSize);

    // --- zwp_linux_dmabuf_v1 helpers ---

    int createDmabufFormatTableFd(uint32_t* outSize);

    // Emits the full zwp_linux_dmabuf_feedback_v1 sequence (v4).
    void sendDmabufFeedback(int clientFd, uint32_t feedbackId);

    // Imports a client DMA-BUF and composites it onto the ANativeWindow.
    // Primary path: AHardwareBuffer import (hypervisor gralloc); fallback: mmap of
    // the linear DMA-BUF. The fallback guarantees a frame is shown even when the
    // vendor gralloc rejects a raw native_handle.
    bool importAndRenderDmabuf(const std::shared_ptr<DmabufBuffer>& buffer);

    // Sends wl_surface.enter(wl_output) once per surface. Nested compositors such as
    // Aquamarine wait for the output enter event to latch the output scale/refresh and
    // to start driving their render loop (Hyprland's startCompositor -> .socket.sock).
    void sendSurfaceEnterIfNeeded(WaylandClient& client, ClientSurface& surface);

    // --- zwp_linux_explicit_synchronization_v1 helpers (TASK-029) ---

    // Waits for an explicit-sync acquire fence before the buffer is read. dma-fence
    // fds are pollable; the bounded wait keeps a stuck producer from freezing the
    // whole session (the frame is presented anyway, as a compositor must).
    static void waitOnAcquireFence(int fd, int timeoutMs);

    // Implicit-sync handshake for the CPU read path. Clients that do not speak
    // zwp_linux_explicit_synchronization_v1 (Hyprland/Aquamarine does not bind it)
    // publish their write fence through the dma-buf itself, so exporting the buffer's
    // read fence is what keeps the mmap copy from racing the guest's GPU render.
    static void waitOnDmabufImplicitSync(int fd);

    // Creates a native fence that signals once the queued GL work for this frame
    // (texture upload + draw) has completed, so the guest may reuse the dma-buf
    // without the bridge still sampling it. Returns -1 when EGL cannot provide one.
    int createGlReleaseFenceFd();

    // Answers every zwp_linux_buffer_release_v1 object created for this commit. The
    // protocol replaces wl_buffer.release for explicitly synchronized surfaces, so the
    // guest learns when the buffer is free through a release fence (or immediately).
    void sendExplicitBufferRelease(int clientFd, ClientSurface& surface, bool gpuPresented);

    // Process a single Wayland message from a client
    void dispatchMessage(WaylandClient& client, uint32_t objId, uint16_t opcode,
                         const uint8_t* payload, size_t payloadLen);

    void eventLoop();

    std::atomic<bool> m_running;
    int m_serverFd;
    int m_lockFd{-1};
    std::string m_socketDir;
    std::string m_socketPath;
    std::string m_lockPath;
    std::thread m_serverThread;
    std::recursive_mutex m_mutex;

    int m_flushSignalPipe[2] = {-1, -1};
    std::atomic<float> m_refreshRateHz{60.0f};
    std::thread m_pacingThread;
    int m_pacingWakeRead{-1};
    int m_pacingWakeWrite{-1};
    std::mutex m_pacingMutex;
    std::vector<std::pair<int, uint32_t>> m_pendingFrameCallbacks;
    int m_flushSignalRead{-1};
    int m_flushSignalWrite{-1};
    std::atomic<int64_t> m_lastVsyncNs{0};

    ANativeWindow* m_nativeWindow;
    int m_width;
    int m_height;
    float m_scale;

    // 144Hz Frame pacing telemetry
    uint64_t m_frameCount{0};
    uint64_t m_pacingFrameCount{0};
    std::chrono::steady_clock::time_point m_lastPacingLogTime{std::chrono::steady_clock::now()};
    std::chrono::steady_clock::time_point m_lastFrameTime{std::chrono::steady_clock::now()};
    double m_totalFrameTimeMs{0.0};
    double m_minFrameTimeMs{9999.0};
    double m_maxFrameTimeMs{0.0};

    std::unordered_map<int, WaylandClient> m_clients;
    std::atomic<int> m_activeClients;
    std::vector<WaylandGlobal> m_globals;
    std::atomic<uint32_t> m_serial;

    std::mutex m_inputMutex;
    TabletToolState m_tabletState;
    // --- Overlay cursor (TASK-025) -----------------------------------------
    // Aquamarine hands us the client cursor via wl_pointer.set_cursor; we cache
    // its shm pixels and composite it straight into the ANativeWindow so pointer
    // motion never forces a full 3200x2136 output re-blit.
    struct CursorImage {
        std::vector<uint32_t> pixels; // Android RGBA_8888, premultiplied
        int width = 0;
        int height = 0;
        int hotX = 0;
        int hotY = 0;
        bool valid() const { return width > 0 && height > 0 && !pixels.empty(); }
    };

    // --- GPU presentation (EGL/GLES2 on the ANativeWindow) -----------------
    EGLDisplay m_eglDisplay = EGL_NO_DISPLAY;
    EGLSurface m_eglSurface = EGL_NO_SURFACE;
    EGLContext m_eglContext = EGL_NO_CONTEXT;
    GLuint m_glProgram = 0;
    GLuint m_glTexture = 0;
    GLuint m_glVbo = 0;
    GLint m_glScaleUniform = -1;
    GLint m_glPosAttr = -1;
    GLint m_glTexAttr = -1;
    GLint m_glSampler = -1;
    int m_glTexWidth = 0;
    int m_glTexHeight = 0;
    // TASK-035: set when a surface maps, unmaps or resizes (or on the first frame
    // after ensureGlPresenter()); forces a clean full-frame (0,0,srcW,srcH) upload
    // so stale regions can never survive a composition change.
    bool m_fullFrameUploadPending = true;
    bool m_glTried = false;
    bool m_glReady = false;
    bool m_glEs3 = false;
    bool m_glVideo[4] = {false, false, false, false};

    // --- Live performance / dynamic render scale (TASK-025) ----------------
    std::atomic<float> m_renderScale{1.0f};   // 0.35 .. 1.0
    std::atomic<float> m_actualFps{0.0f};
    std::atomic<uint64_t> m_blitCounter{0};

    // --- Zero-copy DMA-BUF import (TASK-029) -------------------------------
    DmabufImportProbe m_importProbe;
    std::atomic<uint64_t> m_zeroCopyFrames{0};

    // --- Inverted Gralloc AHB Pool & ASurfaceControl Direct Scanout --------
    struct AhbAllocReq {
        uint32_t width;
        uint32_t height;
        uint32_t bpp;
        uint32_t flags;
    };
    struct AhbAllocResp {
        int32_t status;
        uint32_t strideBytes;
        uint64_t sizeBytes;
        uint32_t slotId;
    };
    struct AhbPoolEntry {
        AHardwareBuffer* ahb = nullptr;
        int dmabufFd = -1;
        uint64_t ino = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t strideBytes = 0;
        uint32_t slotId = 0;
        uint64_t lastSeq = 0;
    };

    std::mutex m_ahbMutex;
    std::unordered_map<uint64_t, AhbPoolEntry> m_ahbByInode;
    uint32_t m_nextAhbSlotId{1};
    uint64_t m_ahbUseSeq{0};
    int m_ahbServerFd{-1};
    std::string m_ahbSocketPath;
    std::thread m_ahbThread;
    ASurfaceControl* m_surfaceControl{nullptr};
    std::atomic<uint64_t> m_directScanoutFrames{0};

    void destroySurfaceControl();

    bool presentAhbDirectScanout(AHardwareBuffer* ahb, int width, int height, int acquireFenceFd);

    // TASK-049: zero-copy presentation of a pooled host AHardwareBuffer via
    // EGLImage sampling (scaled/letterboxed geometry, where 1:1 scanout does
    // not apply). BGRA_8888 AHBs only — the quad shader swizzles .bgr.
    bool presentPooledAhbViaGl(AHardwareBuffer* ahb, uint32_t width, uint32_t height);

    AHardwareBuffer* lookupAhbByFd(int fd);

    void startAhbPoolServer();

    void stopAhbPoolServer();

    void ahbPoolLoop();

    CursorImage m_cursorImage;
    std::vector<uint8_t> m_windowShadow; // clean copy of the last full frame
    int m_shadowWidth = 0;
    int m_shadowHeight = 0;
    int m_shadowStride = 0;
    int m_cursorDrawnX = -1;
    int m_cursorDrawnY = -1;

    PointerState m_pointerState;
    std::atomic<bool> m_pendingPointerMotion{false};
    uint32_t m_physicalModifiersDown{0};
    uint32_t m_depressedModifiers{0};
    uint32_t m_lockedModifiers{0};

    std::mutex m_clipboardMutex;
    std::string m_clipboardMime;
    std::vector<uint8_t> m_clipboardBytes;
    bool m_clipboardDirtyForHost{false};
    uint32_t m_nextOfferId{0xFF000000u};
    int m_activeDataSourceClientFd{-1};
    uint32_t m_activeDataSourceId{0};
    WaylandClipboardRelay m_clipboardRelay;
};
