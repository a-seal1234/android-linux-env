#include "vfs_internal.h"

/* ============================================================================
 * Virtual /dev/dri/renderD128 Tracking & DRM Emulation (Lock-Free Hot Path)
 * ============================================================================ */


uint64_t g_dri_fd_mask[MAX_TRACKED_FDS / 64];

/* ============================================================================
 * TASK-049: KGSL / dma-heap device fd tracking + audit tracer
 * ========================================================================= */

uint64_t g_dev_fd_mask[MAX_TRACKED_FDS / 64];

bool is_dev_fd(int fd) {
    if (__builtin_expect(fd < 0 || fd >= MAX_TRACKED_FDS, 0)) return false;
    uint64_t word = __atomic_load_n(&g_dev_fd_mask[fd >> 6], __ATOMIC_RELAXED);
    return ((word >> (fd & 63)) & 1ULL) != 0;
}

void set_dev_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_or(&g_dev_fd_mask[fd >> 6], 1ULL << (fd & 63), __ATOMIC_RELEASE);
    }
}

void clear_dev_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_and(&g_dev_fd_mask[fd >> 6], ~(1ULL << (fd & 63)), __ATOMIC_RELEASE);
    }
}

bool is_kgsl_path(const char *path) {
    if (path == NULL) return false;
    return strncmp(path, "/dev/kgsl-3d", 12) == 0;
}

bool is_dma_heap_path(const char *path) {
    return path != NULL && strncmp(path, "/dev/dma_heap/", 15) == 0;
}

bool is_dev_open_trackable(const char *path) {
    return is_kgsl_path(path) || is_dma_heap_path(path) ||
           is_dri_path(path) ||
           (path != NULL && strncmp(path, "/dev/udmabuf", 12) == 0);
}

/* Human-readable fd target + size, for trace lines. */
void alw_dev_fd_info(int fd, char *out, size_t outsz) {
    out[0] = '\0';
    if (fd < 0) { snprintf(out, outsz, "fd=<neg>"); return; }
    char path[64], link[256];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    ssize_t ln = (real_readlinkat != NULL)
                   ? real_readlinkat(AT_FDCWD, path, link, sizeof(link) - 1) : -1;
    struct stat st;
    int have_st = (fstat(fd, &st) == 0);
    if (ln > 0) {
        link[ln] = '\0';
        snprintf(out, outsz, "%s size=%lld ino=%llu", link,
                 have_st ? (long long)st.st_size : -1LL,
                 have_st ? (unsigned long long)st.st_ino : 0ULL);
    } else {
        snprintf(out, outsz, "fd=%d size=%lld", fd,
                 have_st ? (long long)st.st_size : -1LL);
    }
}

/* KGSL UAPI ioctl numbers (msm_kgsl.h, KGSL_IOC_TYPE 0x09) used by the
 * guest Mesa kgsl Gallium driver + the kernel dma-heap/DRM front ends. */
#define ALW_KGSL_IOC_DEVICE_GETPROPERTY  0xC0180902UL
#define ALW_KGSL_IOC_GPUMEM_ALLOC_ID     0xC0300934UL
#define ALW_KGSL_IOC_GPUMEM_FREE_ID     0xC0080935UL
#define ALW_KGSL_IOC_TIMESTAMP_EVENT    0xC0200933UL
#define ALW_KGSL_IOC_GPUMEM_SYNC_CACHE  0x40200937UL
#define ALW_KGSL_IOC_GPUOBJ_IMPORT      0xC0200948UL
#define ALW_KGSL_IOC_GPUOBJ_INFO        0xC0300947UL
#define ALW_KGSL_IOC_GPUOBJ_SYNC        0x40100949UL
#define ALW_KGSL_IOC_GPU_COMMAND        0xC040094AUL
#define ALW_DMA_HEAP_IOCTL_ALLOC_TR     0xC0184800UL
#define ALW_DRM_IOCTL_MODE_CREATE_DUMB_TR 0xC02064B2UL

bool alw_dev_trace_enabled(void) {
    static int s_enabled = -1;
    if (__atomic_load_n(&s_enabled, __ATOMIC_RELAXED) < 0) {
        int enabled = getenv("ALW_KGSL_TRACE") != NULL;
        __atomic_store_n(&s_enabled, enabled, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&s_enabled, __ATOMIC_RELAXED) != 0;
}

/* Append-only trace log, raw syscalls only (never recurses into hooked I/O).
 * The path is VFS-translated first (a raw openat of the literal guest path
 * would hit the host /tmp, which does not exist in the app namespace), so
 * the log lands in <fakefs>/tmp/alw_kgsl_trace.log. */
static void alw_dev_trace_write(const char *buf, int n) {
    static int s_fd = -2; /* -2 = unset, -1 = unavailable */
    if (__atomic_load_n(&s_fd, __ATOMIC_RELAXED) == -2) {
        char tpath[PATH_MAX];
        const char *tp = translate_path("/tmp/alw_kgsl_trace.log",
                                        tpath, sizeof(tpath));
        int fd = (int)raw_syscall6(SYS_openat, (long)AT_FDCWD, (long)tp,
                                   (long)(O_WRONLY | O_CREAT | O_APPEND),
                                   0644, 0, 0);
        __atomic_store_n(&s_fd, fd, __ATOMIC_RELAXED);
    }
    int fd = __atomic_load_n(&s_fd, __ATOMIC_RELAXED);
    if (fd >= 0 && n > 0) {
        /* Prepend "[pid=N] " so multi-process guest sessions stay
         * correlatable in the shared append-only log. */
        long pid = (long)raw_syscall6(SYS_getpid, 0, 0, 0, 0, 0, 0);
        char head[32];
        int hn = snprintf(head, sizeof(head), "[pid=%ld] ", pid);
        if (hn > 0 && hn < (int)sizeof(head)) {
            char line[320];
            int ln = snprintf(line, sizeof(line), "%.*s%.*s", hn, head, n, buf);
            if (ln > 0) {
                (void)raw_syscall6(SYS_write, (long)fd, (long)line, (long)ln, 0, 0, 0);
                return;
            }
        }
        (void)raw_syscall6(SYS_write, (long)fd, (long)buf, (long)n, 0, 0, 0);
    }
}

void alw_dev_open_trace(const char *path, int fd) {
    if (!alw_dev_trace_enabled()) return;
    char buf[192];
    int n = snprintf(buf, sizeof(buf), "open fd=%d path=%s\n", fd, path ? path : "?");
    alw_dev_trace_write(buf, n);
}

void alw_dev_trace_raw(const char *buf, int n) {
    if (!alw_dev_trace_enabled()) return;
    alw_dev_trace_write(buf, n);
}

void alw_dev_ioctl_trace(int fd, unsigned long request, void *arg) {
    if (!alw_dev_trace_enabled() || arg == NULL) {
        if (!alw_dev_trace_enabled()) return;
        char buf[128];
        int n = snprintf(buf, sizeof(buf), "ioctl fd=%d req=%lx (no arg)\n",
                         fd, request);
        alw_dev_trace_write(buf, n);
        return;
    }
    /* Trace-time only: resolve the fd target to label the fd kind. */
    char path[64], link[256];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    ssize_t ln = (real_readlinkat != NULL)
                   ? real_readlinkat(AT_FDCWD, path, link, sizeof(link) - 1) : -1;
    const char *kind = "other";
    if (ln > 0) {
        link[ln] = '\0';
        if (strstr(link, "kgsl") != NULL) kind = "kgsl";
        else if (strstr(link, "dma_heap") != NULL) kind = "dmaheap";
        else if (strstr(link, "renderD128") != NULL) kind = "dri";
    }
    char buf[256];
    int n;
    switch (request) {
    case ALW_KGSL_IOC_GPUMEM_ALLOC_ID: {
        /* struct kgsl_gpumem_alloc_id { u32 id; u32 flags; size_t size;
         * size_t mmapsize; unsigned long gpuaddr; unsigned long pad[2]; } */
        struct { uint32_t id; uint32_t flags; uint64_t size;
                 uint64_t mmapsize; uint64_t gpuaddr; } *a = arg;
        n = snprintf(buf, sizeof(buf),
                     "ioctl fd=%d %s req=%lx GPUMEM_ALLOC_ID id=%u flags=%lx size=%llu mmapsize=%llu gpuaddr=%lx\n",
                     fd, kind, request, a->id, (unsigned long)a->flags,
                     (unsigned long long)a->size, (unsigned long long)a->mmapsize,
                     (unsigned long)a->gpuaddr);
        break;
    }
    case ALW_KGSL_IOC_GPUMEM_FREE_ID: {
        uint32_t id = *(uint32_t *)arg;
        n = snprintf(buf, sizeof(buf), "ioctl fd=%d %s req=%lx GPUMEM_FREE_ID id=%u\n",
                     fd, kind, request, id);
        break;
    }
    case ALW_KGSL_IOC_GPUOBJ_IMPORT: {
        /* struct kgsl_gpuobj_import { u64 priv; u64 priv_len; u64 flags;
         * u32 type; u32 id; } — priv points at type-specific data. */
        struct { uint64_t priv; uint64_t priv_len; uint64_t flags;
                 uint32_t type; uint32_t id; } *a = arg;
        int priv_fd = (a->priv && a->priv_len >= sizeof(int))
                        ? *(int *)(uintptr_t)a->priv : -1;
        char fdinfo[256];
        alw_dev_fd_info(priv_fd, fdinfo, sizeof(fdinfo));
        n = snprintf(buf, sizeof(buf),
                     "ioctl fd=%d %s req=%lx GPUOBJ_IMPORT type=%u id=%u priv_fd=%d [%s] priv_len=%llu flags=%lx\n",
                     fd, kind, request, a->type, a->id, priv_fd, fdinfo,
                     (unsigned long long)a->priv_len, (unsigned long)a->flags);
        break;
    }
    case ALW_KGSL_IOC_GPUOBJ_INFO: {
        struct { uint64_t gpuaddr; uint64_t flags; uint64_t size;
                 uint64_t va_len; uint64_t va_addr; uint32_t id; } *a = arg;
        n = snprintf(buf, sizeof(buf),
                     "ioctl fd=%d %s req=%lx GPUOBJ_INFO id=%u size=%llu va_len=%llu gpuaddr=%lx\n",
                     fd, kind, request, a->id, (unsigned long long)a->size,
                     (unsigned long long)a->va_len, (unsigned long)a->gpuaddr);
        break;
    }
    case ALW_DMA_HEAP_IOCTL_ALLOC_TR: {
        /* struct dma_heap_allocation_data { u64 len; u32 fd; u32 fd_flags;
         * u64 heap_flags; } */
        struct { uint64_t len; uint32_t fd; uint32_t fd_flags;
                 uint64_t heap_flags; } *a = arg;
        n = snprintf(buf, sizeof(buf),
                     "ioctl fd=%d %s req=%lx DMA_HEAP_ALLOC len=%llu fd=%u fd_flags=%x heap=%lx\n",
                     fd, kind, request, (unsigned long long)a->len,
                     a->fd, a->fd_flags, (unsigned long)a->heap_flags);
        break;
    }
    case ALW_DRM_IOCTL_MODE_CREATE_DUMB_TR: {
        struct { uint32_t h; uint32_t w; uint32_t bpp; uint32_t flags;
                 uint32_t handle; uint32_t pitch; uint64_t size; } *a = arg;
        n = snprintf(buf, sizeof(buf),
                     "ioctl fd=%d %s req=%lx CREATE_DUMB %ux%ux%u flags=%x\n",
                     fd, kind, request, a->w, a->h, a->bpp, a->flags);
        break;
    }
    default: {
        /* Per-frame spam suppression: log only the first 20 occurrences of
         * the high-frequency ioctls (sync/command/timestamp). */
        static __thread unsigned spam_count[8];
        static const unsigned long spam_reqs[8] = {
            0x40100949UL, 0x40200937UL, 0xC040094AUL, 0xC0200933UL,
            0x400C0907UL, 0x40040914UL, 0xC0080913UL, 0xC0180902UL
        };
        int suppressed = 0;
        for (int i = 0; i < 8; i++) {
            if (request == spam_reqs[i]) {
                if (spam_count[i] >= 20) { suppressed = 1; break; }
                spam_count[i]++;
            }
        }
        if (suppressed) return;
        /* Dump only as many bytes as the ioctl number's size field allows
         * (bits 16-29), so we never read past the caller's arg struct. */
        unsigned nr = (unsigned)(request >> 8) & 0xff;
        unsigned type = (unsigned)(request >> 24) & 0xff;
        unsigned sz = (unsigned)((request >> 16) & 0x3fff);
        if (sz > 48) sz = 48;
        if (type == 0x09 || type == 'd' || type == 'H') {
            const uint64_t *w = (const uint64_t *)arg;
            unsigned long w0 = sz >= 8 ? (unsigned long)w[0] : 0;
            unsigned long w1 = sz >= 16 ? (unsigned long)w[1] : 0;
            n = snprintf(buf, sizeof(buf),
                         "ioctl fd=%d %s req=%lx nr=0x%x sz=%u w0=%lx w1=%lx\n",
                         fd, kind, request, nr, sz, w0, w1);
        } else {
            n = snprintf(buf, sizeof(buf), "ioctl fd=%d %s req=%lx\n",
                         fd, kind, request);
        }
        break;
    }
    }
    alw_dev_trace_write(buf, n);
}

bool is_dri_fd(int fd) {
    if (__builtin_expect(fd < 0 || fd >= MAX_TRACKED_FDS, 0)) return false;
    uint64_t word = __atomic_load_n(&g_dri_fd_mask[fd >> 6], __ATOMIC_RELAXED);
    return ((word >> (fd & 63)) & 1ULL) != 0;
}

void set_dri_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_or(&g_dri_fd_mask[fd >> 6], 1ULL << (fd & 63), __ATOMIC_RELEASE);
    }
}

void clear_dri_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_and(&g_dri_fd_mask[fd >> 6], ~(1ULL << (fd & 63)), __ATOMIC_RELEASE);
    }
}

bool is_dri_path(const char *path) {
    return path != NULL && strcmp(path, DRI_GUEST_PATH) == 0;
}

bool is_dri_stat_target(const char *path) {
    return path != NULL && (strcmp(path, DRI_GUEST_PATH) == 0 || strcmp(path, "renderD128") == 0);
}

/* Minimal DRM & DMA-BUF heap UAPI */
struct alw_drm_version {
    int version_major;
    int version_minor;
    int version_patchlevel;
    size_t name_len;
    char *name;
    size_t date_len;
    char *date;
    size_t desc_len;
    char *desc;
};

struct alw_drm_get_cap {
    uint64_t capability;
    uint64_t value;
};

struct alw_drm_set_client_cap {
    uint64_t capability;
    uint64_t value;
};

struct alw_drm_gem_close {
    uint32_t handle;
    uint32_t pad;
};

struct alw_drm_mode_create_dumb {
    uint32_t height;
    uint32_t width;
    uint32_t bpp;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

struct alw_drm_mode_map_dumb {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

struct alw_drm_mode_destroy_dumb {
    uint32_t handle;
};

struct alw_drm_prime_handle {
    uint32_t handle;
    uint32_t flags;
    int32_t fd;
};

struct alw_drm_mode_card_res {
    uint64_t fb_id_ptr;
    uint64_t crtc_id_ptr;
    uint64_t connector_id_ptr;
    uint64_t encoder_id_ptr;
    uint32_t count_fbs;
    uint32_t count_crtcs;
    uint32_t count_connectors;
    uint32_t count_encoders;
    uint32_t min_width;
    uint32_t max_width;
    uint32_t min_height;
    uint32_t max_height;
};

struct alw_drm_mode_crtc {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors;
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t x;
    uint32_t y;
    uint32_t gamma_size;
    uint32_t mode_valid;
    uint32_t mode_clock;
    uint16_t mode_hdisplay;
    uint16_t mode_hsync_start;
    uint16_t mode_hsync_end;
    uint16_t mode_htotal;
    uint16_t mode_hskew;
    uint16_t mode_vdisplay;
    uint16_t mode_vsync_start;
    uint16_t mode_vsync_end;
    uint16_t mode_vtotal;
    uint16_t mode_vscan;
    uint32_t mode_flags;
    uint32_t mode_type;
    uint32_t mode_name[8];
};

struct alw_drm_mode_fb_cmd {
    uint32_t fb_id;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t depth;
    uint32_t handle;
};

struct alw_drm_mode_fb_cmd2 {
    uint32_t fb_id;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t flags;
    uint32_t handles[4];
    uint32_t pitches[4];
    uint32_t offsets[4];
    uint64_t modifier[4];
};

struct alw_dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};

#define ALW_DRM_IOCTL_VERSION            _IOWR('d', 0x00, struct alw_drm_version)
#define ALW_DRM_IOCTL_GEM_CLOSE          _IOW('d', 0x09, struct alw_drm_gem_close)
#define ALW_DRM_IOCTL_GET_CAP            _IOWR('d', 0x0c, struct alw_drm_get_cap)
#define ALW_DRM_IOCTL_SET_CLIENT_CAP     _IOW('d', 0x0d, struct alw_drm_set_client_cap)
#define ALW_DRM_IOCTL_PRIME_HANDLE_TO_FD _IOWR('d', 0x2d, struct alw_drm_prime_handle)
#define ALW_DRM_IOCTL_PRIME_FD_TO_HANDLE _IOWR('d', 0x2e, struct alw_drm_prime_handle)
#define ALW_DRM_IOCTL_MODE_GETRESOURCES  _IOWR('d', 0xA0, struct alw_drm_mode_card_res)
#define ALW_DRM_IOCTL_MODE_GETCRTC       _IOWR('d', 0xA1, struct alw_drm_mode_crtc)
#define ALW_DRM_IOCTL_MODE_SETCRTC       _IOWR('d', 0xA2, struct alw_drm_mode_crtc)
#define ALW_DRM_IOCTL_MODE_ADDFB         _IOWR('d', 0xAE, struct alw_drm_mode_fb_cmd)
#define ALW_DRM_IOCTL_MODE_RMFB          _IOWR('d', 0xAF, uint32_t)
#define ALW_DRM_IOCTL_MODE_CREATE_DUMB   _IOWR('d', 0xb2, struct alw_drm_mode_create_dumb)
#define ALW_DRM_IOCTL_MODE_MAP_DUMB      _IOWR('d', 0xb3, struct alw_drm_mode_map_dumb)
#define ALW_DRM_IOCTL_MODE_DESTROY_DUMB  _IOWR('d', 0xb4, struct alw_drm_mode_destroy_dumb)
#define ALW_DRM_IOCTL_MODE_ADDFB2        _IOWR('d', 0xB8, struct alw_drm_mode_fb_cmd2)
#define ALW_DRM_IOCTL_SET_MASTER         0x641e
#define ALW_DRM_IOCTL_DROP_MASTER        0x641f
#define ALW_DMA_HEAP_IOCTL_ALLOC         _IOWR('H', 0x0, struct alw_dma_heap_allocation_data)

#define ALW_DRM_CAP_DUMB_BUFFER         0x1
#define ALW_DRM_CAP_PRIME               0x5
#define ALW_DRM_CAP_TIMESTAMP_MONOTONIC 0x6
#define ALW_DRM_CAP_ADDFB2_MODIFIERS    0x10
#define ALW_DRM_CAP_SYNCOBJ             0x13

typedef struct {
    uint32_t handle;
    int bo_fd;
    bool owns_fd;
    uint64_t size;
    /* TASK-049: true when bo_fd came from the host AHardwareBuffer pool
     * (alw-ahb.sock); ahbSlotId identifies it for the v2 release message. */
    bool fromAhb;
    uint32_t ahbSlotId;
} alw_dri_bo_t;

static alw_dri_bo_t g_dri_bos[MAX_DRI_BOS];
static uint32_t g_next_dri_handle = 1;
static pthread_mutex_t g_dri_bo_lock = PTHREAD_MUTEX_INITIALIZER;

static alw_dri_bo_t *dri_find_bo_locked(uint32_t handle) {
    if (handle == 0) return NULL;
    for (size_t i = 0; i < MAX_DRI_BOS; i++) {
        if (g_dri_bos[i].handle == handle) return &g_dri_bos[i];
    }
    return NULL;
}

static alw_dri_bo_t *dri_alloc_bo_locked(int bo_fd, bool owns_fd, uint64_t size) {
    for (size_t i = 0; i < MAX_DRI_BOS; i++) {
        if (g_dri_bos[i].handle == 0) {
            uint32_t h = g_next_dri_handle++;
            if (g_next_dri_handle == 0) g_next_dri_handle = 1;
            g_dri_bos[i].handle = h;
            g_dri_bos[i].bo_fd = bo_fd;
            g_dri_bos[i].owns_fd = owns_fd;
            g_dri_bos[i].size = size;
            g_dri_bos[i].fromAhb = false;
            g_dri_bos[i].ahbSlotId = 0;
            return &g_dri_bos[i];
        }
    }
    return NULL;
}

/* ============================================================================
 * TASK-049: Host-allocated AHardwareBuffer pool client (alw-ahb.sock)
 *
 * The host bridge (bridge/wayland) runs an "inverted gralloc" pool server:
 * each request allocates a host AHardwareBuffer (Adreno gralloc, BGRA8888,
 * GPU_SAMPLED|FRAMEBUFFER|OVERLAY) and returns its dma-buf fd over
 * SCM_RIGHTS. When guest frame buffers are backed by such fds, the host
 * presents them with zero CPU copies (ASurfaceTransaction_setBuffer scanout
 * or EGLImage sampling) instead of the 2-7 ms mmap + glTexSubImage2D path.
 *
 * Wire protocol (mirrors AhbAllocReq/AhbAllocResp in
 * bridge/wayland/src/main/cpp/wayland_bridge_internal.h):
 *   alloc:   req{width,height,bpp,flags}     -> resp{status,strideBytes,
 *                                              sizeBytes,slotId} + 1 fd
 *   release: req{slotId,0,0,flags=2}         -> resp{status=0,...}, no fd
 *   flags: 0 = exact size, 1 = full-surface expansion, 2 = release by slotId.
 * Kill switch: ALW_AHB_POOL=0 disables the client (legacy kernel dma-heap).
 * ========================================================================= */

struct alw_ahb_req {
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t flags;
};

struct alw_ahb_resp {
    int32_t status;
    uint32_t strideBytes;
    uint64_t sizeBytes;
    uint32_t slotId;
};

/* A full 3200x2136x4 frame is ~27.3 MB; anything below 512 KiB is a
 * cursor/OSD surface that never reaches the presentation path, so it keeps
 * the kernel dma-heap allocation. */
#define ALW_AHB_MIN_LEN 0x80000ULL

static bool alw_ahb_client_enabled(void) {
    static int s_enabled = -1;
    if (__atomic_load_n(&s_enabled, __ATOMIC_RELAXED) < 0) {
        const char *v = getenv("ALW_AHB_POOL");
        int enabled = (v == NULL || v[0] != '0') ? 1 : 0;
        __atomic_store_n(&s_enabled, enabled, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&s_enabled, __ATOMIC_RELAXED) != 0;
}

/* TASK-049 diagnostics: ALW_AHB_DEBUG=1 appends one line per pool attempt to
 * /tmp/alw_ahb_debug.log (guest path; VFS-rewritten to fakefs). Raw syscalls
 * only, so the logger can never recurse into the hooked libc I/O. */
static void alw_ahb_debug(const char *event, long a, long b) {
    static int s_fd = -2; /* -2 = unset, -1 = unavailable */
    if (__atomic_load_n(&s_fd, __ATOMIC_RELAXED) == -2) {
        int enabled = getenv("ALW_AHB_DEBUG") != NULL;
        int fd = -1;
        if (enabled) {
            char tpath[PATH_MAX];
            const char *tp = translate_path("/tmp/alw_ahb_debug.log",
                                            tpath, sizeof(tpath));
            fd = (int)raw_syscall6(SYS_openat, (long)AT_FDCWD, (long)tp,
                                   (long)(O_WRONLY | O_CREAT | O_APPEND),
                                   0644, 0, 0);
        }
        __atomic_store_n(&s_fd, fd, __ATOMIC_RELAXED);
    }
    int fd = __atomic_load_n(&s_fd, __ATOMIC_RELAXED);
    if (fd < 0) return;
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%s a=%ld b=%ld\n", event, a, b);
    if (n > 0) {
        (void)raw_syscall6(SYS_write, (long)fd, (long)buf, (long)n, 0, 0, 0);
    }
}

/* One request/response round-trip. Returns the received dma-buf fd (>= 0,
 * caller-owned) for allocations, -1 for a release ack, or -1 on failure.
 * The response is read with recvmsg so the SCM_RIGHTS payload is not
 * discarded by a plain recv(). */
static int alw_ahb_roundtrip(const struct alw_ahb_req *req,
                             struct alw_ahb_resp *resp_out) {
    int sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const char *env_path = getenv("ALW_AHB_SOCKET");
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s",
             (env_path != NULL && env_path[0] != '\0')
                 ? env_path : "/tmp/rt/alw-ahb.sock");
    /* connect() runs through the LD_FAST UDS translation: the guest path
     * /tmp/rt/alw-ahb.sock lands on the host bridge runtime dir, while an
     * explicit ALW_AHB_SOCKET host path passes through untouched. */
    if (connect(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "connect_fail:%s", addr.sun_path);
        alw_ahb_debug(msg, 0, (long)errno);
        close(sfd);
        return -1;
    }
    if (send(sfd, req, sizeof(*req), MSG_NOSIGNAL) != (ssize_t)sizeof(*req)) {
        close(sfd);
        return -1;
    }
    struct alw_ahb_resp resp;
    int recv_fd = -1;
    ssize_t got = 0;
    while (got < (ssize_t)sizeof(resp)) {
        char cmsg_buf[CMSG_SPACE(sizeof(int))];
        memset(cmsg_buf, 0, sizeof(cmsg_buf));
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        struct iovec iov;
        iov.iov_base = (char *)&resp + got;
        iov.iov_len = sizeof(resp) - (size_t)got;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = cmsg_buf;
        msg.msg_controllen = sizeof(cmsg_buf);
        ssize_t r = recvmsg(sfd, &msg, 0);
        if (r <= 0) break;
        got += r;
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg != NULL && cmsg->cmsg_level == SOL_SOCKET &&
            cmsg->cmsg_type == SCM_RIGHTS &&
            (size_t)cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            memcpy(&recv_fd, CMSG_DATA(cmsg), sizeof(int));
        }
    }
    close(sfd);
    if (got != (ssize_t)sizeof(resp) || resp.status != 0) return -1;
    if (resp_out != NULL) *resp_out = resp;
    return recv_fd;
}

/* Try to back one guest buffer with a host AHardwareBuffer. Returns the
 * pooled dma-buf fd (>= 0) or -1 when the pool is disabled/unreachable or
 * the host cannot represent the layout. */
static int alw_ahb_alloc(uint32_t w, uint32_t h, uint32_t bpp, uint32_t flags,
                         uint32_t *pitch_out, uint64_t *size_out,
                         uint32_t *slot_out) {
    if (!alw_ahb_client_enabled() || w == 0 || h == 0) return -1;
    struct alw_ahb_req req;
    req.width = w;
    req.height = h;
    req.bpp = bpp;
    req.flags = flags;
    struct alw_ahb_resp resp;
    int fd = alw_ahb_roundtrip(&req, &resp);
    if (fd < 0) {
        alw_ahb_debug("alloc_fail", (long)w, (long)h);
        return -1;
    }
    alw_ahb_debug("alloc_ok", (long)fd, (long)resp.slotId);
    if (pitch_out != NULL) *pitch_out = resp.strideBytes;
    if (size_out != NULL) *size_out = resp.sizeBytes;
    if (slot_out != NULL) *slot_out = resp.slotId;
    return fd;
}

/* v2 release: tell the host the guest is done with a pooled slot so it can
 * free the AHardwareBuffer instead of relying on the LRU (tearing guard:
 * never evict a buffer the guest still renders into). */
static void alw_ahb_release(uint32_t slot_id) {
    if (slot_id == 0 || !alw_ahb_client_enabled()) return;
    struct alw_ahb_req req;
    req.width = slot_id;
    req.height = 0;
    req.bpp = 0;
    req.flags = 2;
    struct alw_ahb_resp resp;
    (void)alw_ahb_roundtrip(&req, &resp);
}

/* ==========================================================================
 * TASK-049 (Freedreno KGSL zero-copy spike): pooled dma-heap substitution.
 *
 * On-device audit (2026-12-07, ALW_KGSL_TRACE) proved the guest Mesa kgsl
 * driver allocates every frame/scanout BO through DMA_HEAP_IOCTL_ALLOC on
 * /dev/dma_heap/system, imports it into KGSL itself via IOCTL_KGSL_GPUOBJ_IMPORT
 * (type=3, KGSL_USER_MEM_TYPE_DMABUF — verified to accept pooled gralloc
 * dma-bufs on-device) and "exports" it by dup()ing the original fd. So
 * substituting the dma-heap fd with a pooled AHardwareBuffer fd makes the
 * host lookupAhbByFd() inode match hit with no KGSL-object faking at all.
 *
 * Slot lifetime: the guest duplicates pooled fds through paths LD_FAST does
 * not hook (fcntl F_DUPFD_CLOEXEC), so close/dup-based refcounting would
 * release slots that are still live (observed on-device: every slot released
 * ~2 ms after allocation, emptying the pool). Pooled dma-heap slots are
 * therefore kept until the host LRU (use-aware, cap 64) or the session
 * teardown release reclaims them.
 * ======================================================================== */

/* Kill switch for the dma-heap -> pooled-AHB substitution (independent of
 * the master ALW_AHB_POOL client switch): ALW_AHB_KGSL=0 restores the pure
 * kernel dma-heap path for frame BOs. */
static bool alw_ahb_kgsl_path_enabled(void) {
    static int s_enabled = -1;
    if (__atomic_load_n(&s_enabled, __ATOMIC_RELAXED) < 0) {
        const char *v = getenv("ALW_AHB_KGSL");
        int enabled = (v == NULL || v[0] != '0') ? 1 : 0;
        __atomic_store_n(&s_enabled, enabled, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&s_enabled, __ATOMIC_RELAXED) != 0;
}

/* TASK-049: DMA_HEAP direct-alloc hook shared by both ioctl() branches.
 * GBM/Aquamarine/Mesa-kgsl allocate frame BOs through DMA_HEAP_IOCTL_ALLOC
 * (byte size in `len`; /dev/dma_heap/system on the FREEDRENO_KGSL path);
 * backing them with pooled host AHardwareBuffers keeps presentation
 * zero-copy.
 *
 * Encoding: protocol v2 flags=1 ("full-surface expansion") carries the raw
 * byte size packed as width=len_lo32 / height=len_hi32; the host allocates
 * a panel-width (m_width) buffer whose size covers the request, so the
 * guest row layout (its own surface stride) always agrees with the pooled
 * buffer's stride. The host enforces the tight panel-width stride and
 * rejects anything it cannot represent; we additionally require the
 * returned size to cover the request, else fall back to the kernel. */
#define ALW_AHB_DMAHEAP_MAX_LEN (256ULL * 1024 * 1024)

static bool alw_drm_try_ahb_dma_heap(struct alw_dma_heap_allocation_data *ha) {
    if (ha == NULL) return false;
    if (!alw_ahb_client_enabled() || !alw_ahb_kgsl_path_enabled()) return false;
    const uint64_t len = ha->len;
    if (len < ALW_AHB_MIN_LEN || len > ALW_AHB_DMAHEAP_MAX_LEN) return false;
    struct alw_ahb_req req;
    req.width = (uint32_t)(len & 0xffffffffULL);
    req.height = (uint32_t)(len >> 32);
    req.bpp = 32;
    req.flags = 1; /* host: expand to panel width by byte size */
    struct alw_ahb_resp resp;
    int ahb_fd = alw_ahb_roundtrip(&req, &resp);
    if (ahb_fd < 0) {
        alw_ahb_debug("dmaheap_pool_fail", (long)(len >> 20), 0);
        return false;
    }
    if (resp.sizeBytes < len) {
        close(ahb_fd);
        alw_ahb_debug("dmaheap_size_reject", (long)(len >> 20),
                      (long)(resp.sizeBytes >> 20));
        return false;
    }
    ha->fd = (uint32_t)ahb_fd;
    alw_ahb_debug("dmaheap_pooled", (long)(len >> 20), (long)resp.slotId);
    if (alw_dev_trace_enabled()) {
        char buf[160];
        int n = snprintf(buf, sizeof(buf),
                         "dmaheap_pooled len=%llu size=%llu stride=%u slot=%u fd=%d\n",
                         (unsigned long long)len,
                         (unsigned long long)resp.sizeBytes,
                         resp.strideBytes, resp.slotId, ahb_fd);
        alw_dev_trace_raw(buf, n);
    }
    return true;
}


/* ============================================================================
 * Zero-Overhead Hot-Path ioctl() & mmap() with Virtual DRM Emulation
 * ============================================================================ */

int emulate_dri_ioctl(int fd, unsigned long request, unsigned long arg) {
    if (request == ALW_DRM_IOCTL_VERSION) {
        struct alw_drm_version *v = (struct alw_drm_version *)arg;
        if (!v) { errno = EINVAL; return -1; }
        v->version_major = 1;
        v->version_minor = 0;
        v->version_patchlevel = 0;
        if (v->name && v->name_len >= 5) memcpy(v->name, "vgem", 5);
        v->name_len = 5;
        if (v->date && v->date_len >= 9) memcpy(v->date, "20260101", 9);
        v->date_len = 9;
        const char *desc = "ALW virtual DRM render node";
        size_t dlen = strlen(desc) + 1;
        if (v->desc && v->desc_len >= dlen) memcpy(v->desc, desc, dlen);
        v->desc_len = dlen;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_GET_CAP) {
        struct alw_drm_get_cap *c = (struct alw_drm_get_cap *)arg;
        if (!c) { errno = EINVAL; return -1; }
        switch (c->capability) {
            case ALW_DRM_CAP_DUMB_BUFFER:         c->value = 1; break;
            case ALW_DRM_CAP_PRIME:               c->value = 1 | 2; break;
            case ALW_DRM_CAP_TIMESTAMP_MONOTONIC: c->value = 1; break;
            case ALW_DRM_CAP_ADDFB2_MODIFIERS:    c->value = 1; break;
            case ALW_DRM_CAP_SYNCOBJ:             c->value = 0; break;
            default:                              c->value = 0; break;
        }
        return 0;
    }
    if (request == ALW_DRM_IOCTL_SET_CLIENT_CAP ||
        request == ALW_DRM_IOCTL_SET_MASTER ||
        request == ALW_DRM_IOCTL_DROP_MASTER ||
        request == ALW_DRM_IOCTL_MODE_SETCRTC ||
        request == ALW_DRM_IOCTL_MODE_RMFB) {
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_CREATE_DUMB) {
        struct alw_drm_mode_create_dumb *d = (struct alw_drm_mode_create_dumb *)arg;
        if (!d || d->width == 0 || d->height == 0) { errno = EINVAL; return -1; }
        uint32_t bpp = d->bpp ? d->bpp : 32;
        alw_ahb_debug("create_dumb_hook", (long)d->width, (long)d->height);
        /* TASK-049: prefer a host-allocated AHardwareBuffer so the frame can
         * be presented zero-copy (ASurfaceControl scanout / EGLImage sampling).
         * The guest is told the host stride/size, so row layout always agrees.
         * Fall back to the kernel dma-heap when the pool is disabled or
         * unreachable (ALW_AHB_POOL=0 kill switch). */
        uint32_t ahb_pitch = 0;
        uint64_t ahb_size = 0;
        uint32_t ahb_slot = 0;
        int ahb_fd = alw_ahb_alloc(d->width, d->height, bpp, 0,
                                   &ahb_pitch, &ahb_size, &ahb_slot);
        if (ahb_fd >= 0 && ahb_pitch > 0 && ahb_size > 0) {
            pthread_mutex_lock(&g_dri_bo_lock);
            alw_dri_bo_t *ahb_bo = dri_alloc_bo_locked(ahb_fd, true, ahb_size);
            uint32_t ahb_handle = ahb_bo ? ahb_bo->handle : 0;
            if (ahb_bo) {
                ahb_bo->fromAhb = true;
                ahb_bo->ahbSlotId = ahb_slot;
            }
            pthread_mutex_unlock(&g_dri_bo_lock);
            if (ahb_handle != 0) {
                d->pitch = ahb_pitch;
                d->size = ahb_size;
                d->handle = ahb_handle;
                return 0;
            }
            close(ahb_fd);
        } else if (ahb_fd >= 0) {
            close(ahb_fd);
        }
        d->pitch = d->width * bpp / 8;
        d->size = (uint64_t)d->pitch * d->height;
        struct alw_dma_heap_allocation_data alloc;
        memset(&alloc, 0, sizeof(alloc));
        alloc.len = d->size;
        alloc.fd_flags = O_RDWR | O_CLOEXEC;
        if (real_ioctl(fd, ALW_DMA_HEAP_IOCTL_ALLOC, &alloc) < 0) return -1;
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_alloc_bo_locked((int)alloc.fd, true, d->size);
        uint32_t handle = bo ? bo->handle : 0;
        pthread_mutex_unlock(&g_dri_bo_lock);
        if (handle == 0) {
            close((int)alloc.fd);
            errno = ENOMEM;
            return -1;
        }
        d->handle = handle;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_MAP_DUMB) {
        struct alw_drm_mode_map_dumb *m = (struct alw_drm_mode_map_dumb *)arg;
        if (!m) { errno = EINVAL; return -1; }
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_find_bo_locked(m->handle);
        pthread_mutex_unlock(&g_dri_bo_lock);
        if (!bo) { errno = EINVAL; return -1; }
        m->pad = 0;
        m->offset = ((uint64_t)m->handle) << 16;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_DESTROY_DUMB || request == ALW_DRM_IOCTL_GEM_CLOSE) {
        uint32_t handle = *(uint32_t *)arg;
        uint32_t released_slot = 0;
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_find_bo_locked(handle);
        if (bo) {
            if (bo->bo_fd >= 0 && bo->owns_fd) close(bo->bo_fd);
            /* TASK-049 v2: release pooled slots so the host frees the
             * AHardwareBuffer instead of LRU-evicting a live buffer. */
            if (bo->fromAhb) released_slot = bo->ahbSlotId;
            bo->bo_fd = -1;
            bo->handle = 0;
            bo->fromAhb = false;
            bo->ahbSlotId = 0;
        }
        pthread_mutex_unlock(&g_dri_bo_lock);
        if (released_slot != 0) alw_ahb_release(released_slot);
        return 0;
    }
    if (request == ALW_DRM_IOCTL_PRIME_HANDLE_TO_FD) {
        struct alw_drm_prime_handle *p = (struct alw_drm_prime_handle *)arg;
        if (!p) { errno = EINVAL; return -1; }
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_find_bo_locked(p->handle);
        int bo_fd = bo ? bo->bo_fd : -1;
        pthread_mutex_unlock(&g_dri_bo_lock);
        if (bo_fd < 0) { errno = EINVAL; return -1; }
        int dup_fd = (p->flags & O_CLOEXEC)
                         ? fcntl(bo_fd, F_DUPFD_CLOEXEC, 0)
                         : dup(bo_fd);
        if (dup_fd < 0) return -1;
        p->fd = dup_fd;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_PRIME_FD_TO_HANDLE) {
        struct alw_drm_prime_handle *p = (struct alw_drm_prime_handle *)arg;
        if (!p || p->fd < 0) { errno = EINVAL; return -1; }
        struct stat st;
        uint64_t sz = (fstat(p->fd, &st) == 0) ? (uint64_t)st.st_size : 0;
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_alloc_bo_locked(p->fd, false, sz);
        uint32_t handle = bo ? bo->handle : 0;
        pthread_mutex_unlock(&g_dri_bo_lock);
        if (handle == 0) { errno = ENOMEM; return -1; }
        p->handle = handle;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_GETRESOURCES) {
        struct alw_drm_mode_card_res *r = (struct alw_drm_mode_card_res *)arg;
        if (!r) { errno = EINVAL; return -1; }
        if (r->count_crtcs == 0 && r->count_connectors == 0 &&
            r->count_encoders == 0 && r->count_fbs == 0) {
            r->count_crtcs = 1;
        }
        if (!r->min_width) r->min_width = 1;
        if (!r->max_width) r->max_width = 16384;
        if (!r->min_height) r->min_height = 1;
        if (!r->max_height) r->max_height = 16384;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_GETCRTC) {
        struct alw_drm_mode_crtc *c = (struct alw_drm_mode_crtc *)arg;
        if (!c) { errno = EINVAL; return -1; }
        if (!c->crtc_id) c->crtc_id = 1;
        c->fb_id = 0;
        c->gamma_size = 0;
        c->mode_valid = 0;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_ADDFB) {
        struct alw_drm_mode_fb_cmd *fb = (struct alw_drm_mode_fb_cmd *)arg;
        if (!fb) { errno = EINVAL; return -1; }
        fb->fb_id = 1;
        return 0;
    }
    if (request == ALW_DRM_IOCTL_MODE_ADDFB2) {
        struct alw_drm_mode_fb_cmd2 *fb2 = (struct alw_drm_mode_fb_cmd2 *)arg;
        if (!fb2) { errno = EINVAL; return -1; }
        fb2->fb_id = 1;
        return 0;
    }
    if (request == ALW_DMA_HEAP_IOCTL_ALLOC && arg != 0) {
        /* TASK-049: GBM/Aquamarine allocate frame BOs through DMA_HEAP on the
         * virtual render node fd; back them with pooled host AHardwareBuffers
         * so presentation stays zero-copy (see alw_drm_try_ahb_dma_heap). */
        if (alw_drm_try_ahb_dma_heap((struct alw_dma_heap_allocation_data *)arg)) {
            return 0;
        }
    }
    return real_ioctl(fd, request, arg);
}


int ioctl(int fd, unsigned long request, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, request);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_ioctl, fd, (long)request, (long)arg, 0, 0, 0);
    }
    if (__builtin_expect(alw_dev_trace_enabled(), 0) &&
        (is_dev_fd(fd) || is_dri_fd(fd))) {
        alw_dev_ioctl_trace(fd, request, (void *)arg);
    }
    if (__builtin_expect(!is_dri_fd(fd), 1)) {
        /* TASK-049: guests that open /dev/dma_heap/{system,qcom,system}
         * directly (passthrough) allocate frame BOs here; back them with
         * pooled host AHardwareBuffers when the layout is representable. */
        if (request == ALW_DMA_HEAP_IOCTL_ALLOC && arg != 0 &&
            alw_drm_try_ahb_dma_heap((struct alw_dma_heap_allocation_data *)arg)) {
            return 0;
        }
        int rc = (int)raw_syscall6(SYS_ioctl, fd, (long)request, (long)arg, 0, 0, 0);
        /* TIOCGWINSZ: Android denies ioctl on app-owned/stderr fds; kitty
         * `fast_data_types.spawn` + shells need a window size. On rc!=0 with
         * EACCES/EPERM/ENOTTY, synthesize a sane size and return success.
         * TIOCSWINSZ (set size) is NOT intercepted here. */
#ifdef TIOCGWINSZ
        if (rc < 0 && (errno == EACCES || errno == EPERM || errno == ENOTTY) && request == TIOCGWINSZ && arg) {
            struct winsize *ws = (struct winsize *)(uintptr_t)arg;
            if (ws->ws_row == 0) ws->ws_row = 24;
            if (ws->ws_col == 0) ws->ws_col = 80;
            ws->ws_xpixel = 0;
            ws->ws_ypixel = 0;
            errno = 0;
            return 0;
        }
#endif
        /* TIOCGPGRP/TIOCSPGRP: Android app domains deny these on app-owned pts
         * (raw ioctl fails with ENOTTY). Route through the foreground pgrp table
         * so tcgetpgrp() round-trips and bash -i sees itself as foreground.
         * TIOCGPGRP: keep the raw result when it works, otherwise write the
         * table/fallback pgrp into *arg. TIOCSPGRP: store in the table and
         * always succeed (the raw TIOCSPGRP is best-effort inside tcsetpgrp). */
        if (request == TIOCGPGRP) {
            if (rc == 0) return 0;
            if (arg) {
                *(pid_t *)(uintptr_t)arg = alw_pgrp_for_fd(fd);
                errno = 0;
                return 0;
            }
        }
        if (request == TIOCSPGRP) {
            if (arg) {
                tcsetpgrp(fd, *(const pid_t *)(uintptr_t)arg);
                errno = 0;
                return 0;
            }
        }
        /* Swallow ONLY on the error path: a working ioctl (rc == 0, e.g.
         * TIOCSWINSZ on a valid pts) is returned untouched, and only
         * SELinux/PRoot-style EACCES/EPERM denials are converted to success.
         * /dev/kgsl-3d0 + DRM ioctls take the is_dri_fd() branch above and
         * are never touched. TIOCSWINSZ is not swallowed. */
        if (rc < 0 && (errno == EACCES || errno == EPERM) && alw_ioctl_swallow(request)) {
            errno = 0;
            return 0;
        }
        return rc;
    }
    return emulate_dri_ioctl(fd, request, arg);
}

static void alw_dev_mmap_trace(int fd, unsigned long length, unsigned long long offset) {
    if (!alw_dev_trace_enabled()) return;
    if (!is_dev_fd(fd) && !is_dri_fd(fd)) return;
    char buf[256];
    char fdinfo[256];
    alw_dev_fd_info(fd, fdinfo, sizeof(fdinfo));
    int n = snprintf(buf, sizeof(buf), "mmap fd=%d [%s] len=%lu off=%llx\n",
                     fd, fdinfo, length, offset);
    alw_dev_trace_write(buf, n);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        long r = raw_syscall6(SYS_mmap, (long)addr, (long)length, prot, flags, fd, (long)offset);
        return (void *)r;
    }
    resolve_syms();
    alw_dev_mmap_trace(fd, (unsigned long)length, (unsigned long long)offset);
    if (__builtin_expect(!is_dri_fd(fd) || offset == 0, 1)) {
        return real_mmap(addr, length, prot, flags, fd, offset);
    }
    uint32_t handle = (uint32_t)((uint64_t)offset >> 16);
    pthread_mutex_lock(&g_dri_bo_lock);
    alw_dri_bo_t *bo = dri_find_bo_locked(handle);
    int bo_fd = bo ? bo->bo_fd : -1;
    pthread_mutex_unlock(&g_dri_bo_lock);
    if (bo_fd >= 0) {
        return real_mmap(addr, length, prot, flags, bo_fd, 0);
    }
    return real_mmap(addr, length, prot, flags, fd, offset);
}

void *mmap64(void *addr, size_t length, int prot, int flags, int fd, off64_t offset) {
    resolve_syms();
    alw_dev_mmap_trace(fd, (unsigned long)length, (unsigned long long)offset);
    if (__builtin_expect(!is_dri_fd(fd) || offset == 0, 1)) {
        return real_mmap64 ? real_mmap64(addr, length, prot, flags, fd, offset)
                           : real_mmap(addr, length, prot, flags, fd, (off_t)offset);
    }
    uint32_t handle = (uint32_t)((uint64_t)offset >> 16);
    pthread_mutex_lock(&g_dri_bo_lock);
    alw_dri_bo_t *bo = dri_find_bo_locked(handle);
    int bo_fd = bo ? bo->bo_fd : -1;
    pthread_mutex_unlock(&g_dri_bo_lock);
    if (bo_fd >= 0) {
        return real_mmap64 ? real_mmap64(addr, length, prot, flags, bo_fd, 0)
                           : real_mmap(addr, length, prot, flags, bo_fd, 0);
    }
    return real_mmap64 ? real_mmap64(addr, length, prot, flags, fd, offset)
                       : real_mmap(addr, length, prot, flags, fd, (off_t)offset);
}

/* ============================================================================
 * libdrm Interposers for Virtual /dev/dri/renderD128 (matches libalw_drm.so)
 * ============================================================================ */

typedef struct {
    char **nodes;
    int available_nodes;
    int bustype;
    void *businfo;
    void *deviceinfo;
} alw_drmDevice;

#define ALW_DRM_NODE_RENDER 2
#define ALW_DRM_NODE_MAX    3

static int alw_is_virtual_drm_fd(int fd) {
    if (is_dri_fd(fd)) return 1;
    if (fd < 0) return 0;
    char proc[64], link[256];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
    ssize_t n = real_readlinkat ? real_readlinkat(AT_FDCWD, proc, link, sizeof(link) - 1) : -1;
    if (n <= 0) return 0;
    link[n] = '\0';
    return strstr(link, "dma_heap") != NULL || strstr(link, "renderD128") != NULL;
}

static alw_drmDevice *alw_make_virtual_device(void) {
    /* Allocate extra trailing space for drmDevice.businfo / deviceinfo (DRM_BUS_PLATFORM = 2)
     * so Mesa dri2/freedreno never dereferences NULL on PCI (bustype 0) or platform checks. */
    alw_drmDevice *d = calloc(1, sizeof(*d) + 256);
    if (!d) return NULL;
    d->nodes = calloc(ALW_DRM_NODE_MAX, sizeof(char *));
    if (!d->nodes) { free(d); return NULL; }
    d->nodes[ALW_DRM_NODE_RENDER] = strdup(DRI_GUEST_PATH);
    d->available_nodes = 1 << ALW_DRM_NODE_RENDER;
    d->bustype = 2; /* DRM_BUS_PLATFORM */
    d->businfo = calloc(1, 256);
    d->deviceinfo = calloc(1, 256);
    return d;
}

char *drmGetRenderDeviceNameFromFd(int fd) {
    static char *(*real_fn)(int) = NULL;
    if (alw_is_virtual_drm_fd(fd)) return strdup(DRI_GUEST_PATH);
    if (!real_fn) real_fn = dlsym(RTLD_NEXT, "drmGetRenderDeviceNameFromFd");
    return real_fn ? real_fn(fd) : NULL;
}

char *drmGetDeviceNameFromFd2(int fd) {
    static char *(*real_fn)(int) = NULL;
    if (alw_is_virtual_drm_fd(fd)) return strdup(DRI_GUEST_PATH);
    if (!real_fn) real_fn = dlsym(RTLD_NEXT, "drmGetDeviceNameFromFd2");
    return real_fn ? real_fn(fd) : NULL;
}

int drmGetDevice2(int fd, unsigned int flags, void **device) {
    static int (*real_fn)(int, unsigned int, void **) = NULL;
    if (alw_is_virtual_drm_fd(fd)) {
        if (!device) return -1;
        *device = alw_make_virtual_device();
        return *device ? 0 : -1;
    }
    if (!real_fn) real_fn = dlsym(RTLD_NEXT, "drmGetDevice2");
    return real_fn ? real_fn(fd, flags, device) : -1;
}

int drmGetDeviceFromDevId(unsigned long dev_id, unsigned int flags, void **device) {
    (void)dev_id;
    (void)flags;
    if (!device) return -1;
    *device = alw_make_virtual_device();
    return *device ? 0 : -1;
}

int drmGetDevices2(unsigned int flags, void **devices, int max_devices) {
    (void)flags;
    if (!devices) return 1;
    if (max_devices <= 0) return 0;
    devices[0] = alw_make_virtual_device();
    return devices[0] ? 1 : 0;
}

int drmIsMaster(int fd) {
    (void)fd;
    return 0;
}

