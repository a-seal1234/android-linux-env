#include "vfs_internal.h"

/* ============================================================================
 * Virtual /dev/dri/renderD128 Tracking & DRM Emulation (Lock-Free Hot Path)
 * ============================================================================ */


uint64_t g_dri_fd_mask[MAX_TRACKED_FDS / 64];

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
            return &g_dri_bos[i];
        }
    }
    return NULL;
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
        pthread_mutex_lock(&g_dri_bo_lock);
        alw_dri_bo_t *bo = dri_find_bo_locked(handle);
        if (bo) {
            if (bo->bo_fd >= 0 && bo->owns_fd) close(bo->bo_fd);
            bo->bo_fd = -1;
            bo->handle = 0;
        }
        pthread_mutex_unlock(&g_dri_bo_lock);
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
    if (__builtin_expect(!is_dri_fd(fd), 1)) {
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

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        long r = raw_syscall6(SYS_mmap, (long)addr, (long)length, prot, flags, fd, (long)offset);
        return (void *)r;
    }
    resolve_syms();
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

