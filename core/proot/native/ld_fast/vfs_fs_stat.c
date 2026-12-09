#include "vfs_internal.h"

/* ============================================================================
 * Virtual /proc/mounts and /proc/self/mountinfo
 *
 * On Android the guest root "/" is an alias for <ALW_LD_FAST_ROOT>, which lives
 * on the writable /data partition (f2fs). The host /proc/mounts and
 * /proc/self/mountinfo list "/" as the read-only erofs system partition, so
 * `df` and `fastfetch` report the guest as full / read-only. Intercept opens
 * of these proc files and serve a virtual copy in which the "/" entry is
 * replaced by the "/data" entry (writable f2fs on the /data device). The
 * virtual copy is written to an unlinked temp file under <fakefs>/tmp and the
 * fd returned.
 * =========================================================================== */

int is_proc_mount_table(const char *path) {
    if (!path || !path[0]) return 0;
    if (strcmp(path, "/proc/mounts") == 0) return 1;
    if (strcmp(path, "/proc/self/mountinfo") == 0) return 1;
    if (strncmp(path, "/proc/", 6) == 0) {
        const char *p = path + 6;
        char pidbuf[16];
        size_t i = 0;
        while (p[i] >= '0' && p[i] <= '9' && i < sizeof(pidbuf) - 1) {
            pidbuf[i] = p[i++];
        }
        pidbuf[i] = '\0';
        if (i == 0 || strcmp(p + i, "/mountinfo") != 0) return 0;
        char self[16];
        snprintf(self, sizeof(self), "%d", (int)getpid());
        if (strcmp(pidbuf, self) == 0) return 1;
    }
    return 0;
}

/* Extract the `field_idx`-th (0-based) space-separated field from [line, end). */
static const char *nth_space_field(const char *line, const char *end, int field_idx,
                                   size_t *out_len) {
    const char *p = line;
    for (int f = 0; f < field_idx; f++) {
        while (p < end && *p != ' ') p++;
        if (p >= end) return NULL;
        p++; /* skip single space */
    }
    const char *fstart = p;
    while (p < end && *p != ' ') p++;
    *out_len = (size_t)(p - fstart);
    return fstart;
}

/* Locate a line in /proc/mounts (field_idx=1) or mountinfo (field_idx=4)
 * whose mount point field equals `mp`. */
static char *find_mounts_line(char *content, size_t len, const char *mp, int field_idx) {
    size_t mplen = strlen(mp);
    char *line = content;
    char *end = content + len;
    while (line < end) {
        char *eol = strchr(line, '\n');
        const char *lend = eol ? eol : end;
        size_t flen = 0;
        const char *f = nth_space_field(line, lend, field_idx, &flen);
        if (f && flen == mplen && strncmp(f, mp, flen) == 0) return line;
        if (!eol) break;
        line = eol + 1;
    }
    return NULL;
}

/* Build the virtual mount table: replace the "/" line with the "/data" line
 * (mount point rewritten to "/"). `is_mountinfo` selects field 4 (mountinfo)
 * instead of field 1 (/proc/mounts). Returns a newly allocated buffer of
 * *out_len bytes, or NULL if the /data or / line is not found. */
static char *virtualize_mounts(char *content, size_t len, size_t *out_len, int is_mountinfo) {
    int field_idx = is_mountinfo ? 4 : 1;
    char *data_line = find_mounts_line(content, len, "/data", field_idx);
    char *root_line = find_mounts_line(content, len, "/", field_idx);
    if (!data_line || !root_line) return NULL;

    char *data_eol = strchr(data_line, '\n');
    size_t data_len = data_eol ? (size_t)(data_eol - data_line)
                               : (size_t)(content + len - data_line);

    /* Build the replacement: copy data_line, change the "/data" field to "/". */
    char *newroot = malloc(data_len + 1);
    if (!newroot) return NULL;
    memcpy(newroot, data_line, data_len);
    newroot[data_len] = '\0';
    size_t flen = 0;
    const char *f = nth_space_field(newroot, newroot + data_len, field_idx, &flen);
    if (f && flen == 5 && strncmp(f, "/data", 5) == 0) {
        char *mf = (char *)f;
        memmove(mf + 1, mf + 5, strlen(mf + 5) + 1);
        mf[0] = '/';
    }

    char *root_eol = strchr(root_line, '\n');
    size_t before_len = (size_t)(root_line - content);
    size_t nr_len = strlen(newroot);
    char *rest = root_eol ? root_eol : content + len;
    size_t rest_len = (size_t)(content + len - rest);
    char *out = malloc(before_len + nr_len + rest_len + 1);
    if (!out) { free(newroot); return NULL; }
    memcpy(out, content, before_len);
    memcpy(out + before_len, newroot, nr_len);
    memcpy(out + before_len + nr_len, rest, rest_len);
    size_t off = before_len + nr_len + rest_len;
    out[off] = '\0';
    *out_len = off;
    free(newroot);
    return out;
}

/* Serve a virtual /proc/mounts or /proc/self/mountinfo, returning an open fd. */
int serve_proc_mount_table(const char *path) {
    int is_mountinfo = (strcmp(path, "/proc/mounts") != 0);
    const char *real_path = is_mountinfo ? "/proc/self/mountinfo" : "/proc/mounts";
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)real_path,
                               O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return fd;
    char *buf = NULL;
    size_t cap = 0, len = 0;
    char chunk[8192];
    for (;;) {
        ssize_t n = (ssize_t)raw_syscall6(SYS_read, (long)fd, (long)chunk,
                                          sizeof(chunk), 0, 0, 0);
        if (n < 0) { raw_syscall6(SYS_close, (long)fd, 0, 0, 0, 0, 0); free(buf); return -1; }
        if (n == 0) break;
        if (len + (size_t)n + 1 > cap) {
            cap = cap ? cap * 2 : 65536;
            if (cap < len + (size_t)n + 1) cap = len + (size_t)n + 1;
            char *nb = realloc(buf, cap);
            if (!nb) { raw_syscall6(SYS_close, (long)fd, 0, 0, 0, 0, 0); free(buf); return -1; }
            buf = nb;
        }
        memcpy(buf + len, chunk, (size_t)n);
        len += (size_t)n;
    }
    raw_syscall6(SYS_close, (long)fd, 0, 0, 0, 0, 0);
    if (!buf) return -1;
    buf[len] = '\0';

    size_t vlen = 0;
    char *vbuf = virtualize_mounts(buf, len, &vlen, is_mountinfo);
    if (!vbuf) {
        vbuf = buf; /* fall back to the real table */
        vlen = len;
    } else {
        free(buf);
    }
    buf = vbuf;

    char tpath[PATH_MAX];
    if (g_fakefs_root[0]) {
        snprintf(tpath, sizeof(tpath), "%s/tmp/alw_mounts.%d", g_fakefs_root, (int)getpid());
    } else {
        snprintf(tpath, sizeof(tpath), "/tmp/alw_mounts.%d", (int)getpid());
    }
    int tfd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)tpath,
                                O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644, 0, 0);
    if (tfd < 0) { free(buf); return -1; }
    size_t off = 0;
    while (off < vlen) {
        ssize_t n = (ssize_t)raw_syscall6(SYS_write, (long)tfd, (long)(buf + off),
                                          (long)(vlen - off), 0, 0, 0);
        if (n < 0) { raw_syscall6(SYS_close, (long)tfd, 0, 0, 0, 0, 0); free(buf); return -1; }
        off += (size_t)n;
    }
    /* Rewind so the returned fd is readable from the start. */
    raw_syscall6(SYS_lseek, (long)tfd, 0L, (long)SEEK_SET, 0, 0, 0);
    /* Unlink so the temp file does not linger; the open fd remains readable. */
    raw_syscall6(SYS_unlinkat, AT_FDCWD, (long)tpath, 0, 0, 0, 0);
    free(buf);
    return tfd;
}

/* ============================================================================
 * File, Stream, Directory, Linker & Metadata Syscall Interceptions
 * =========================================================================== */

int open(const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    /* Android app UIDs cannot linkat(/proc/self/fd/N) (EPERM); signal EOPNOTSUPP
     * so callers like Qt6 QFile::copy fall back to named temporary files. */
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (pathname && pathname[0] == '/' && is_proc_mount_table(pathname)) {
        int fd = serve_proc_mount_table(pathname);
        if (fd >= 0) return fd;
    }
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)pathname, flags, mode, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    bool dri = is_dri_path(pathname);
    if (dri) {
        flags = (flags & ~(O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) | O_RDONLY | O_CLOEXEC;
    }
    char buf[PATH_MAX];
    const char *tpath = (flags & O_NOFOLLOW)
                            ? translate_path(pathname, buf, sizeof(buf))
                            : translate_path_follow(pathname, buf, sizeof(buf));
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)tpath, flags, mode, 0, 0);
    if (dri && fd >= 0) set_dri_fd(fd);
    if (fd >= 0 && is_dev_open_trackable(pathname)) {
        if (is_kgsl_path(pathname) || is_dma_heap_path(pathname) ||
            strncmp(pathname, "/dev/udmabuf", 12) == 0) set_dev_fd(fd);
        alw_dev_open_trace(pathname, fd);
    }
    return fd;
}

int open64(const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (pathname && pathname[0] == '/' && is_proc_mount_table(pathname)) {
        int fd = serve_proc_mount_table(pathname);
        if (fd >= 0) return fd;
    }
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)pathname, flags, mode, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    bool dri = is_dri_path(pathname);
    if (dri) {
        flags = (flags & ~(O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) | O_RDONLY | O_CLOEXEC;
    }
    char buf[PATH_MAX];
    const char *tpath = (flags & O_NOFOLLOW)
                            ? translate_path(pathname, buf, sizeof(buf))
                            : translate_path_follow(pathname, buf, sizeof(buf));
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)tpath, flags, mode, 0, 0);
    if (dri && fd >= 0) set_dri_fd(fd);
    if (fd >= 0 && is_dev_open_trackable(pathname)) {
        if (is_kgsl_path(pathname) || is_dma_heap_path(pathname) ||
            strncmp(pathname, "/dev/udmabuf", 12) == 0) set_dev_fd(fd);
        alw_dev_open_trace(pathname, fd);
    }
    return fd;
}

int __open_2(const char *pathname, int flags) {
    return open(pathname, flags);
}

int __open64_2(const char *pathname, int flags) {
    return open64(pathname, flags);
}

int __openat_2(int dirfd, const char *pathname, int flags) {
    return openat(dirfd, pathname, flags);
}

int __openat64_2(int dirfd, const char *pathname, int flags) {
    return openat64(dirfd, pathname, flags);
}

int openat(int dirfd, const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (pathname && pathname[0] == '/' && is_proc_mount_table(pathname)) {
        int fd = serve_proc_mount_table(pathname);
        if (fd >= 0) return fd;
    }
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_openat, dirfd, (long)pathname, flags, mode, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    bool dri = is_dri_path(pathname);
    if (dri) {
        flags = (flags & ~(O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) | O_RDONLY | O_CLOEXEC;
    }
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & O_NOFOLLOW) ? translate_path(pathname, buf, sizeof(buf))
                                                    : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int fd = (int)raw_syscall6(SYS_openat, dirfd, (long)tpath, flags, mode, 0, 0);
    if (dri && fd >= 0) set_dri_fd(fd);
    if (fd >= 0 && is_dev_open_trackable(pathname)) {
        if (is_kgsl_path(pathname) || is_dma_heap_path(pathname) ||
            strncmp(pathname, "/dev/udmabuf", 12) == 0) set_dev_fd(fd);
        alw_dev_open_trace(pathname, fd);
    }
    return fd;
}

int openat64(int dirfd, const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (pathname && pathname[0] == '/' && is_proc_mount_table(pathname)) {
        int fd = serve_proc_mount_table(pathname);
        if (fd >= 0) return fd;
    }
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_openat, dirfd, (long)pathname, flags, mode, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    bool dri = is_dri_path(pathname);
    if (dri) {
        flags = (flags & ~(O_WRONLY | O_RDWR | O_CREAT | O_TRUNC)) | O_RDONLY | O_CLOEXEC;
    }
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & O_NOFOLLOW) ? translate_path(pathname, buf, sizeof(buf))
                                                    : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int fd = (int)raw_syscall6(SYS_openat, dirfd, (long)tpath, flags, mode, 0, 0);
    if (dri && fd >= 0) set_dri_fd(fd);
    if (fd >= 0 && is_dev_open_trackable(pathname)) {
        if (is_kgsl_path(pathname) || is_dma_heap_path(pathname) ||
            strncmp(pathname, "/dev/udmabuf", 12) == 0) set_dev_fd(fd);
        alw_dev_open_trace(pathname, fd);
    }
    return fd;
}

int openat2(int dirfd, const char *pathname, const struct open_how *how, size_t size) {
    if (how && (how->flags & O_TMPFILE) == O_TMPFILE) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (pathname && pathname[0] == '/' && is_proc_mount_table(pathname)) {
        int fd = serve_proc_mount_table(pathname);
        if (fd >= 0) return fd;
    }
    resolve_syms();
    bool dri = is_dri_path(pathname);
    char buf[PATH_MAX];
    bool nofollow = (how && (how->flags & O_NOFOLLOW));
    const char *tpath = (pathname && pathname[0] == '/')
                            ? (nofollow ? translate_path(pathname, buf, sizeof(buf))
                                        : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int fd = (int)raw_syscall6(SYS_openat2, dirfd, (long)tpath, (long)how, (long)size, 0, 0);
    if (dri && fd >= 0) set_dri_fd(fd);
    if (fd >= 0 && is_dev_open_trackable(pathname)) {
        if (is_kgsl_path(pathname) || is_dma_heap_path(pathname) ||
            strncmp(pathname, "/dev/udmabuf", 12) == 0) set_dev_fd(fd);
        alw_dev_open_trace(pathname, fd);
    }
    return fd;
}

int close(int fd) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    }
    clear_dri_fd(fd);
    clear_dev_fd(fd);
    return (int)raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
}

int dup(int oldfd) {
    resolve_syms();
    int newfd = real_dup ? real_dup(oldfd) : (int)real_syscall(SYS_dup, oldfd);
    if (newfd >= 0) {
        if (is_dri_fd(oldfd)) set_dri_fd(newfd);
        if (is_dev_fd(oldfd)) set_dev_fd(newfd);
    }
    return newfd;
}

int dup2(int oldfd, int newfd) {
    resolve_syms();
    int rc = real_dup2 ? real_dup2(oldfd, newfd) : (int)real_syscall(SYS_dup3, oldfd, newfd, 0);
    if (rc >= 0) {
        if (is_dri_fd(oldfd)) set_dri_fd(rc);
        else clear_dri_fd(rc);
        if (is_dev_fd(oldfd)) set_dev_fd(rc);
        else clear_dev_fd(rc);
    }
    return rc;
}

int dup3(int oldfd, int newfd, int flags) {
    resolve_syms();
    int rc = real_dup3 ? real_dup3(oldfd, newfd, flags) : (int)real_syscall(SYS_dup3, oldfd, newfd, flags);
    if (rc >= 0) {
        if (is_dri_fd(oldfd)) set_dri_fd(rc);
        else clear_dri_fd(rc);
        if (is_dev_fd(oldfd)) set_dev_fd(rc);
        else clear_dev_fd(rc);
    }
    return rc;
}

#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#endif
#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif

static int is_shm_fd(int fd) {
    char proc[64], target[PATH_MAX];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
    ssize_t n = (ssize_t)raw_syscall6(SYS_readlinkat, AT_FDCWD, (long)proc,
                                      (long)target, sizeof(target) - 1, 0, 0);
    if (n <= 0) return 0;
    target[n] = '\0';
    return strstr(target, "/dev/shm/") != NULL || strstr(target, "/tmp/shm/") != NULL;
}

int fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_fcntl, fd, cmd, (long)arg, 0, 0, 0);
    }
    int rc = (int)raw_syscall6(SYS_fcntl, fd, cmd, (long)arg, 0, 0, 0);
    if (rc < 0 && errno == EINVAL && is_shm_fd(fd)) {
        if (cmd == F_GET_SEALS) { errno = 0; return F_SEAL_SHRINK; }
        if (cmd == F_ADD_SEALS) { errno = 0; return 0; }
    }
    if (rc >= 0 && (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC)) {
        if (is_dri_fd(fd)) set_dri_fd(rc);
    }
    return rc;
}

int fcntl64(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_fcntl, fd, cmd, (long)arg, 0, 0, 0);
    }
    int rc = (int)raw_syscall6(SYS_fcntl, fd, cmd, (long)arg, 0, 0, 0);
    if (rc < 0 && errno == EINVAL && is_shm_fd(fd)) {
        if (cmd == F_GET_SEALS) { errno = 0; return F_SEAL_SHRINK; }
        if (cmd == F_ADD_SEALS) { errno = 0; return 0; }
    }
    if (rc >= 0 && (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC)) {
        if (is_dri_fd(fd)) set_dri_fd(rc);
    }
    return rc;
}

FILE *fopen(const char *pathname, const char *mode) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(pathname, buf, sizeof(buf));
    return real_fopen(tpath, mode);
}

FILE *fopen64(const char *pathname, const char *mode) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(pathname, buf, sizeof(buf));
    if (real_fopen64) return real_fopen64(tpath, mode);
    return real_fopen(tpath, mode);
}

FILE *freopen(const char *pathname, const char *mode, FILE *stream) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = pathname ? translate_path_follow(pathname, buf, sizeof(buf)) : NULL;
    return real_freopen(tpath, mode, stream);
}

FILE *freopen64(const char *pathname, const char *mode, FILE *stream) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = pathname ? translate_path_follow(pathname, buf, sizeof(buf)) : NULL;
    if (real_freopen64) return real_freopen64(tpath, mode, stream);
    return real_freopen(tpath, mode, stream);
}

/* setmntent() opens /proc/mounts (or /proc/self/mountinfo) for getmntent().
 * fastfetch and other callers detect the fs type and the read-only flag from
 * this table, so route it through the same virtual copy used by open(). */
FILE *setmntent(const char *filename, const char *type) {
    resolve_syms();
    if (g_initialized && !g_in_init && filename && filename[0] == '/' &&
        is_proc_mount_table(filename)) {
        int fd = serve_proc_mount_table(filename);
        if (fd >= 0) {
            FILE *fp = real_fdopen ? real_fdopen(fd, type) : NULL;
            if (fp) return fp;
            raw_syscall6(SYS_close, (long)fd, 0, 0, 0, 0, 0);
        }
    }
    if (real_setmntent) return real_setmntent(filename, type);
    return NULL;
}

DIR *opendir(const char *name) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(name, buf, sizeof(buf));
    return real_opendir(tpath);
}

DIR *fdopendir(int fd) {
    resolve_syms();
    return real_fdopendir ? real_fdopendir(fd) : NULL;
}

struct dirent *readdir(DIR *dirp) {
    resolve_syms();
    struct dirent *ent = real_readdir(dirp);
    if (ent && strcmp(ent->d_name, "renderD128") == 0) {
        ent->d_type = DT_CHR;
    }
    return ent;
}

struct dirent64 *readdir64(DIR *dirp) {
    resolve_syms();
    struct dirent64 *ent = real_readdir64 ? real_readdir64(dirp) : (struct dirent64 *)real_readdir(dirp);
    if (ent && strcmp(ent->d_name, "renderD128") == 0) {
        ent->d_type = DT_CHR;
    }
    return ent;
}

int scandir(const char *dirp, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **)) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(dirp, buf, sizeof(buf));
    int rc = real_scandir(tpath, namelist, filter, compar);
    return rc;
}

int scandir64(const char *dirp, struct dirent64 ***namelist,
              int (*filter)(const struct dirent64 *),
              int (*compar)(const struct dirent64 **, const struct dirent64 **)) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(dirp, buf, sizeof(buf));
    if (real_scandir64) return real_scandir64(tpath, namelist, filter, compar);
    return real_scandir(tpath, (struct dirent ***)namelist,
                        (int (*)(const struct dirent *))filter,
                        (int (*)(const struct dirent **, const struct dirent **))compar);
}

void *dlopen(const char *filename, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (filename && filename[0] == '/')
                            ? translate_path_follow(filename, buf, sizeof(buf))
                            : filename;
    return real_dlopen(tpath, flags);
}

char *realpath(const char *path, char *resolved_path) {
    resolve_syms();
    if (is_proc_self_exe(path)) {
        char vpath[PATH_MAX];
        ssize_t n = handle_proc_self_exe(AT_FDCWD, path, vpath, sizeof(vpath) - 1);
        if (n > 0) {
            vpath[n] = '\0';
            if (resolved_path) {
                snprintf(resolved_path, PATH_MAX, "%s", vpath);
                return resolved_path;
            }
            return strdup(vpath);
        }
    }
    char buf[PATH_MAX];
    const char *tpath = translate_path(path, buf, sizeof(buf));
    char raw[PATH_MAX];
    if (!real_realpath(tpath, raw)) return NULL;

    char vpath[PATH_MAX];
    reverse_translate_path(raw, vpath, sizeof(vpath));
    if (resolved_path) {
        snprintf(resolved_path, PATH_MAX, "%s", vpath);
        return resolved_path;
    }
    return strdup(vpath);
}

char *canonicalize_file_name(const char *path) {
    return realpath(path, NULL);
}

/*
 * glibc's *fortified* realpath entry point.
 *
 * Code built with _FORTIFY_SOURCE (QtCore, kitty, most distro binaries) does NOT
 * call `realpath`; it calls `__realpath_chk(path, resolved, buflen)`, which is a
 * distinct symbol that the plain `realpath` interposer never sees. Qt then got
 * the *host* canonical path for guest directories, which broke QML module
 * resolution (`module "qs.services" is not installed`) even though the raw
 * directory listing worked. Route it through our translated realpath and honour
 * the caller's buffer size the way glibc does.
 */
char *__realpath_chk(const char *path, char *resolved_path, size_t resolved_len) {
    if (resolved_path != NULL) {
        if (resolved_len < PATH_MAX) {
            errno = ERANGE;
            return NULL;
        }
        return realpath(path, resolved_path);
    }
    errno = EINVAL;
    return NULL;
}

static uid_t g_real_uid = (uid_t)-1;
static gid_t g_real_gid = (gid_t)-1;

static void spoof_stat_owner(struct stat *st) {
    if (!st) return;
    if (g_real_uid == (uid_t)-1) {
        g_real_uid = (uid_t)raw_syscall6(SYS_getuid, 0, 0, 0, 0, 0, 0);
        g_real_gid = (gid_t)raw_syscall6(SYS_getgid, 0, 0, 0, 0, 0, 0);
    }
    if (st->st_uid == g_real_uid) st->st_uid = 0;
    if (st->st_gid == g_real_gid) st->st_gid = 0;
}

static void spoof_stat64_owner(struct stat64 *st) {
    if (!st) return;
    if (g_real_uid == (uid_t)-1) {
        g_real_uid = (uid_t)raw_syscall6(SYS_getuid, 0, 0, 0, 0, 0, 0);
        g_real_gid = (gid_t)raw_syscall6(SYS_getgid, 0, 0, 0, 0, 0, 0);
    }
    if (st->st_uid == g_real_uid) st->st_uid = 0;
    if (st->st_gid == g_real_gid) st->st_gid = 0;
}

static void spoof_dri_stat(struct stat *st) {
    if (!st) return;
    st->st_mode = (mode_t)(S_IFCHR | 0666);
    st->st_rdev = makedev(DRI_DEV_MAJOR, DRI_DEV_MINOR);
}

static void spoof_dri_stat64(struct stat64 *st) {
    if (!st) return;
    st->st_mode = (mode_t)(S_IFCHR | 0666);
    st->st_rdev = makedev(DRI_DEV_MAJOR, DRI_DEV_MINOR);
}

int fstat(int fd, struct stat *statbuf) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_fstat, fd, (long)statbuf, 0, 0, 0, 0);
    }
    int rc = (int)raw_syscall6(SYS_fstat, fd, (long)statbuf, 0, 0, 0, 0);
    if (rc == 0) {
        spoof_stat_owner(statbuf);
        if (is_dri_fd(fd)) spoof_dri_stat(statbuf);
    }
    return rc;
}

int fstat64(int fd, struct stat64 *statbuf) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_fstat, fd, (long)statbuf, 0, 0, 0, 0);
    }
    int rc = (int)raw_syscall6(SYS_fstat, fd, (long)statbuf, 0, 0, 0, 0);
    if (rc == 0) {
        spoof_stat64_owner(statbuf);
        if (is_dri_fd(fd)) spoof_dri_stat64(statbuf);
    }
    return rc;
}

/* ----------------------------------------------------------------------------
 * statvfs / statfs
 *
 * The guest "/" is an alias for <ALW_LD_FAST_ROOT> which lives on the host
 * /data partition (writable f2fs, ~223G). Without interception, statvfs("/")
 * (and therefore `df -h /`, `fastfetch`, and `pacman` disk-space checks) hits
 * the Android erofs system partition (671M, 100%, read-only) and reports the
 * guest as full / read-only. Translate the path to the real backing root and
 * clear ST_RDONLY so the guest sees a writable, correctly-sized filesystem.
 * ---------------------------------------------------------------------------- */

/* Returns the translated host path (via translate_path) or the original path
 * if it is not under the guest root. Caller uses the returned pointer as the
 * real path for the statvfs/statfs syscall. */
static const char *statvfs_translate(const char *path, char *buf, size_t bufsz) {
    if (!g_initialized || !path || path[0] != '/') return path;
    return translate_path(path, buf, bufsz);
}

static int vfs_root_matches(const char *tp) {
    if (!tp || !tp[0]) return 0;
    if (g_profile_root_len > 0 && prefix_match(tp, g_profile_root, g_profile_root_len)) return 1;
    if (g_fakefs_root[0] && prefix_match(tp, g_fakefs_root, strlen(g_fakefs_root))) return 1;
    return 0;
}

/* Core statfs implementation shared by statfs()/statfs64() and the statvfs
 * conversion below. Translates the path and clears ST_RDONLY for guest-root
 * backed filesystems. */
static int statfs_translated(const char *path, struct statfs *buf) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        if (real_statfs) return real_statfs(path, buf);
        return (int)raw_syscall6(SYS_statfs, (long)path, (long)buf, 0, 0, 0, 0);
    }
    char tbuf[PATH_MAX];
    const char *tp = statvfs_translate(path, tbuf, sizeof(tbuf));
    int rc;
    if (real_statfs) {
        rc = real_statfs(tp, buf);
    } else {
        rc = (int)raw_syscall6(SYS_statfs, (long)tp, (long)buf, 0, 0, 0, 0);
    }
    if (rc == 0 && vfs_root_matches(tp)) {
        buf->f_flags &= ~(unsigned int)ST_RDONLY;
    }
    return rc;
}

/* TASK-050 AC-01: aarch64 has no statvfs syscall (__NR_statvfs is undefined)
 * and glibc's statvfs() wrapper fails with ENOSYS on this guest, which broke
 * libalpm's package-cache check inside live sessions ("couldn't find or
 * create package cache, using /tmp/ instead" followed by transaction
 * failures). statfs() works (glibc + raw nr43), so implement statvfs() as a
 * struct statfs -> struct statvfs conversion on the translated path. */
int statvfs(const char *path, struct statvfs *buf) {
    struct statfs sfs;
    if (statfs_translated(path, &sfs) != 0) return -1;
    buf->f_bsize = (unsigned long)sfs.f_bsize;
    buf->f_frsize = (unsigned long)sfs.f_frsize;
    buf->f_blocks = sfs.f_blocks;
    buf->f_bfree = sfs.f_bfree;
    buf->f_bavail = sfs.f_bavail;
    buf->f_files = sfs.f_files;
    buf->f_ffree = sfs.f_ffree;
    buf->f_favail = 0;
#ifdef __aarch64__
    buf->f_fsid = (unsigned long)sfs.f_fsid.__val[0];
#else
    buf->f_fsid = (unsigned long)sfs.f_fsid;
#endif
    buf->f_flag = (unsigned long)sfs.f_flags;
    buf->f_namemax = (unsigned long)sfs.f_namelen;
    return 0;
}

int statvfs64(const char *path, struct statvfs64 *buf) {
    return statvfs(path, (struct statvfs *)buf);
}

int statfs(const char *path, struct statfs *buf) {
    return statfs_translated(path, buf);
}

int statfs64(const char *path, struct statfs64 *buf) {
    return statfs(path, (struct statfs *)buf);
}

int newfstatat(int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_newfstatat, dirfd, (long)pathname, (long)statbuf, flags, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int rc = (int)raw_syscall6(SYS_newfstatat, dirfd, (long)tpath, (long)statbuf, flags, 0, 0);
    if (rc == 0) {
        spoof_stat_owner(statbuf);
        if (is_dri_stat_target(pathname)) spoof_dri_stat(statbuf);
    }
    return rc;
}

int fstatat(int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_newfstatat, dirfd, (long)pathname, (long)statbuf, flags, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int rc = (int)raw_syscall6(SYS_newfstatat, dirfd, (long)tpath, (long)statbuf, flags, 0, 0);
    if (rc == 0) {
        spoof_stat_owner(statbuf);
        if (is_dri_stat_target(pathname)) spoof_dri_stat(statbuf);
    }
    return rc;
}

int fstatat64(int dirfd, const char *pathname, struct stat64 *statbuf, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_newfstatat, dirfd, (long)pathname, (long)statbuf, flags, 0, 0);
    }
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int rc = (int)raw_syscall6(SYS_newfstatat, dirfd, (long)tpath, (long)statbuf, flags, 0, 0);
    if (rc == 0) {
        spoof_stat64_owner(statbuf);
        if (is_dri_stat_target(pathname)) spoof_dri_stat64(statbuf);
    }
    return rc;
}

int statx(int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_statx, dirfd, (long)pathname, flags, mask, (long)statxbuf, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    int rc = (int)raw_syscall6(SYS_statx, dirfd, (long)tpath, flags, mask, (long)statxbuf, 0);
    if (rc == 0 && statxbuf) {
        if (g_real_uid == (uid_t)-1) {
            g_real_uid = (uid_t)raw_syscall6(SYS_getuid, 0, 0, 0, 0, 0, 0);
            g_real_gid = (gid_t)raw_syscall6(SYS_getgid, 0, 0, 0, 0, 0, 0);
        }
        if (statxbuf->stx_uid == g_real_uid) statxbuf->stx_uid = 0;
        if (statxbuf->stx_gid == g_real_gid) statxbuf->stx_gid = 0;
        if (is_dri_stat_target(pathname) || ((flags & AT_EMPTY_PATH) && is_dri_fd(dirfd))) {
            statxbuf->stx_mode = (uint16_t)(S_IFCHR | 0666);
            statxbuf->stx_rdev_major = DRI_DEV_MAJOR;
            statxbuf->stx_rdev_minor = DRI_DEV_MINOR;
        }
    }
    return rc;
}


int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    char buf[PATH_MAX];
    const char *tlink = (linkpath && linkpath[0] == '/') ? translate_path(linkpath, buf, sizeof(buf)) : linkpath;
    return (int)raw_syscall6(SYS_symlinkat, (long)target, newdirfd, (long)tlink, 0, 0, 0);
}

int symlink(const char *target, const char *linkpath) {
    return symlinkat(target, AT_FDCWD, linkpath);
}

int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    char obuf[PATH_MAX], nbuf[PATH_MAX];
    const char *told = (oldpath && oldpath[0] == '/')
                           ? ((flags & AT_SYMLINK_FOLLOW)
                                  ? translate_path_follow(oldpath, obuf, sizeof(obuf))
                                  : translate_path(oldpath, obuf, sizeof(obuf)))
                           : oldpath;
    const char *tnew = (newpath && newpath[0] == '/')
                           ? translate_path(newpath, nbuf, sizeof(nbuf))
                           : newpath;
    return (int)raw_syscall6(SYS_linkat, olddirfd, (long)told, newdirfd, (long)tnew, flags, 0);
}

int link(const char *oldpath, const char *newpath) {
    return linkat(AT_FDCWD, oldpath, AT_FDCWD, newpath, 0);
}

int utimensat(int dirfd, const char *pathname, const struct timespec times[2], int flags) {
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return (int)raw_syscall6(SYS_utimensat, dirfd, (long)tpath, (long)times, flags, 0, 0);
}

ssize_t listxattr(const char *path, char *list, size_t size) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path_follow(path, buf, sizeof(buf)) : path;
    return (ssize_t)raw_syscall6(SYS_listxattr, (long)tp, (long)list, (long)size, 0, 0, 0);
}

ssize_t llistxattr(const char *path, char *list, size_t size) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path(path, buf, sizeof(buf)) : path;
    return (ssize_t)raw_syscall6(SYS_llistxattr, (long)tp, (long)list, (long)size, 0, 0, 0);
}

ssize_t getxattr(const char *path, const char *name, void *value, size_t size) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path_follow(path, buf, sizeof(buf)) : path;
    return (ssize_t)raw_syscall6(SYS_getxattr, (long)tp, (long)name, (long)value, (long)size, 0, 0);
}

ssize_t lgetxattr(const char *path, const char *name, void *value, size_t size) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path(path, buf, sizeof(buf)) : path;
    return (ssize_t)raw_syscall6(SYS_lgetxattr, (long)tp, (long)name, (long)value, (long)size, 0, 0);
}

int setxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path_follow(path, buf, sizeof(buf)) : path;
    return (int)raw_syscall6(SYS_setxattr, (long)tp, (long)name, (long)value, (long)size, flags, 0);
}

int lsetxattr(const char *path, const char *name, const void *value, size_t size, int flags) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path(path, buf, sizeof(buf)) : path;
    return (int)raw_syscall6(SYS_lsetxattr, (long)tp, (long)name, (long)value, (long)size, flags, 0);
}

int removexattr(const char *path, const char *name) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path_follow(path, buf, sizeof(buf)) : path;
    return (int)raw_syscall6(SYS_removexattr, (long)tp, (long)name, 0, 0, 0, 0);
}

int lremovexattr(const char *path, const char *name) {
    char buf[PATH_MAX];
    const char *tp = (path && path[0] == '/') ? translate_path(path, buf, sizeof(buf)) : path;
    return (int)raw_syscall6(SYS_lremovexattr, (long)tp, (long)name, 0, 0, 0, 0);
}

int chown(const char *pathname, uid_t owner, gid_t group) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/') ? translate_path_follow(pathname, buf, sizeof(buf)) : pathname;
    if (real_syscall(SYS_fchownat, AT_FDCWD, tpath, (long)owner, (long)group, 0) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int fchown(int fd, uid_t owner, gid_t group) {
    resolve_syms();
    if (real_syscall(SYS_fchown, fd, (long)owner, (long)group) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int lchown(const char *pathname, uid_t owner, gid_t group) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/') ? translate_path(pathname, buf, sizeof(buf)) : pathname;
    if (real_syscall(SYS_fchownat, AT_FDCWD, tpath, (long)owner, (long)group, AT_SYMLINK_NOFOLLOW) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int fchownat(int dirfd, const char *pathname, uid_t owner, gid_t group, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/') ? translate_path(pathname, buf, sizeof(buf)) : pathname;
    if (real_syscall(SYS_fchownat, dirfd, tpath, (long)owner, (long)group, flags) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int chmod(const char *pathname, mode_t mode) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/') ? translate_path_follow(pathname, buf, sizeof(buf)) : pathname;
    if (real_syscall(SYS_fchmodat, AT_FDCWD, tpath, (long)mode, 0) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int fchmod(int fd, mode_t mode) {
    resolve_syms();
    if (real_syscall(SYS_fchmod, fd, (long)mode) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}

int fchmodat(int dirfd, const char *pathname, mode_t mode, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/') ? translate_path(pathname, buf, sizeof(buf)) : pathname;
    if (real_syscall(SYS_fchmodat, dirfd, tpath, (long)mode, flags) == 0) return 0;
    if (errno == EPERM || errno == EACCES) { errno = 0; return 0; }
    return -1;
}


int stat(const char *pathname, struct stat *statbuf) {
    return fstatat(AT_FDCWD, pathname, statbuf, 0);
}

int lstat(const char *pathname, struct stat *statbuf) {
    return fstatat(AT_FDCWD, pathname, statbuf, AT_SYMLINK_NOFOLLOW);
}

int stat64(const char *pathname, struct stat64 *statbuf) {
    return fstatat64(AT_FDCWD, pathname, statbuf, 0);
}

int lstat64(const char *pathname, struct stat64 *statbuf) {
    return fstatat64(AT_FDCWD, pathname, statbuf, AT_SYMLINK_NOFOLLOW);
}

/* TASK-050 AC-01: aarch64 has no faccessat2 syscall (439 is x86-only; Android
 * seccomp blocks it with SIGSYS/ENETDOWN, which the sigsys handler masks as
 * ENOSYS). pacman/libalpm's cache-dir and package-file readability checks use
 * faccessat2, so remap to faccessat(48), keeping only the flags the kernel
 * accepts (AT_EACCESS); AT_SYMLINK_NOFOLLOW is approximated by follow. */
#if defined(__aarch64__)
#define VFS_FACCESSAT_NR  SYS_faccessat
#define VFS_FACCESSAT_FL  (flags & AT_EACCESS)
#else
#define VFS_FACCESSAT_NR  SYS_faccessat2
#define VFS_FACCESSAT_FL  (flags)
#endif

int faccessat(int dirfd, const char *pathname, int mode, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(VFS_FACCESSAT_NR, dirfd, (long)pathname, mode, VFS_FACCESSAT_FL, 0, 0);
    }
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return (int)raw_syscall6(VFS_FACCESSAT_NR, dirfd, (long)tpath, mode, VFS_FACCESSAT_FL, 0, 0);
}

int faccessat2(int dirfd, const char *pathname, int mode, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(VFS_FACCESSAT_NR, dirfd, (long)pathname, mode, VFS_FACCESSAT_FL, 0, 0);
    }
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return (int)raw_syscall6(VFS_FACCESSAT_NR, dirfd, (long)tpath, mode, VFS_FACCESSAT_FL, 0, 0);
}

int access(const char *pathname, int mode) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_faccessat, AT_FDCWD, (long)pathname, mode, 0, 0, 0);
    }
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    char buf[PATH_MAX];
    const char *tpath = translate_path_follow(pathname, buf, sizeof(buf));
    return (int)raw_syscall6(SYS_faccessat, AT_FDCWD, (long)tpath, mode, 0, 0, 0);
}

int euidaccess(const char *pathname, int mode) {
    return access(pathname, mode);
}

int eaccess(const char *pathname, int mode) {
    return access(pathname, mode);
}

/* TASK-050 AC-01: chroot() is blocked by Android seccomp for apps (SIGSYS ->
 * ENOSYS). pacman/libalpm runs transaction scriptlets and hook subprocesses
 * via chroot(handle->root) + execve("/usr/bin/sh"), which failed with
 * "could not change the root directory (Function not implemented)" inside
 * live sessions. The whole guest path space is already translated onto the
 * host root, so chroot("/") (or the guest root itself) is a semantic no-op. */
int chroot(const char *path) {
    if (!path || path[0] != '/') {
        errno = EINVAL;
        return -1;
    }
    if (path[1] == '\0') return 0; /* "/" */
    /* pacman/libalpm pass the host root as e.g.
     * "/data/data/<pkg>/files/rootfs/<profile>/" while g_profile_root uses
     * the "/data/user/0/..." form; accept both spellings and trailing
     * slashes. */
    char nbuf[PATH_MAX];
    const char *np = path;
    size_t plen = strlen(path);
    while (plen > 1 && path[plen - 1] == '/') plen--;
    if (plen >= sizeof(nbuf)) plen = sizeof(nbuf) - 1;
    memcpy(nbuf, path, plen);
    nbuf[plen] = '\0';
    if (g_profile_root_len > 0 && prefix_match(nbuf, g_profile_root, g_profile_root_len)) return 0;
    if (plen >= 10 && memcmp(nbuf, "/data/data", 10) == 0) {
        char alt[PATH_MAX];
        int n = snprintf(alt, sizeof(alt), "/data/user/0%s", nbuf + 10);
        if (n > 0 && g_profile_root_len > 0 &&
            prefix_match(alt, g_profile_root, g_profile_root_len)) return 0;
    }
#ifdef ALW_VFS_CHROOT_DEBUG
    {
        int dfd = open("/tmp/alw_vfs_chroot_debug.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (dfd >= 0) {
            char ln[512];
            int n = snprintf(ln, sizeof(ln), "chroot MISS path=%s root=%s\n", path, g_profile_root);
            if (n > 0) { ssize_t w = write(dfd, ln, (size_t)n); (void)w; }
            close(dfd);
        }
    }
#endif
    errno = EPERM;
    return -1;
}

/* ============================================================================
 * TASK-057 Phase 1: truncate + inotify_add_watch path translation
 * (matrix §4 truncate row + §12.4 row 2: PRoot intercepts truncate/truncate64
 * and inotify_add_watch with path translation; ftruncate stays fd-based by
 * design — the fd is already bound to the translated file)
 * ============================================================================ */

int truncate(const char *path, off_t length) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_truncate, (long)path, (long)length, 0, 0, 0, 0);
    }
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (path && path[0] == '/')
                            ? translate_path(path, buf, sizeof(buf))
                            : path;
    return real_truncate ? real_truncate(tpath, length)
                         : (int)raw_syscall6(SYS_truncate, (long)tpath, (long)length,
                                             0, 0, 0, 0);
}

/* 64-bit targets: off64_t == off_t and the truncate64 syscall number equals
 * truncate (asm-generic __NR3264_truncate); glibc does not even export
 * truncate64 on 64-bit (guest nm -D verified). Define the hook anyway so
 * stray references resolve through the translation. */
int truncate64(const char *path, off64_t length) {
    return truncate(path, (off_t)length);
}

int inotify_add_watch(int fd, const char *pathname, uint32_t mask) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_inotify_add_watch, fd, (long)pathname, mask,
                                 0, 0, 0);
    }
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((mask & IN_DONT_FOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return real_inotify_add_watch ? real_inotify_add_watch(fd, tpath, mask)
                                  : (int)raw_syscall6(SYS_inotify_add_watch, fd,
                                                      (long)tpath, mask, 0, 0, 0);
}

ssize_t readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (ssize_t)raw_syscall6(SYS_readlinkat, dirfd, (long)pathname, (long)buf, (long)bufsiz, 0, 0);
    }
    if (is_proc_self_exe(pathname)) {
        return handle_proc_self_exe(dirfd, pathname, buf, bufsiz);
    }
    char tbuf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? translate_path(pathname, tbuf, sizeof(tbuf))
                            : pathname;
    ssize_t n = (ssize_t)raw_syscall6(SYS_readlinkat, dirfd, (long)tpath, (long)buf, (long)bufsiz, 0, 0);
    /* TASK-057: /proc/{self,<pid>}/{fd/<n>,cwd} targets resolve to host paths;
     * reverse-translate so the app-data prefix never leaks into the guest.
     * reverse_translate_path() only ever shortens (prefix strip), so the
     * guest result always fits the original bufsiz. */
    if (n > 0 && is_proc_fd_or_cwd_path(pathname)) {
        char tmp[PATH_MAX + 1];
        if ((size_t)n < sizeof(tmp)) {
            memcpy(tmp, buf, (size_t)n);
            tmp[n] = '\0';
            char vpath[PATH_MAX];
            reverse_translate_path(tmp, vpath, sizeof(vpath));
            size_t vlen = strlen(vpath);
            if (vlen <= (size_t)n) {
                memcpy(buf, vpath, vlen);
                return (ssize_t)vlen;
            }
        }
    }
    return n;
}

ssize_t readlink(const char *pathname, char *buf, size_t bufsiz) {
    return readlinkat(AT_FDCWD, pathname, buf, bufsiz);
}

ssize_t __readlinkat_chk(int dirfd, const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    (void)buflen;
    return readlinkat(dirfd, pathname, buf, bufsiz);
}

ssize_t __readlink_chk(const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    (void)buflen;
    return readlinkat(AT_FDCWD, pathname, buf, bufsiz);
}

char *getcwd(char *buf, size_t size) {
    resolve_syms();
    char raw[PATH_MAX];
    if (!real_getcwd(raw, sizeof(raw))) return NULL;
    char vpath[PATH_MAX];
    reverse_translate_path(raw, vpath, sizeof(vpath));
    size_t vlen = strlen(vpath) + 1;
    if (!buf) {
        size_t alloc_sz = size > vlen ? size : vlen;
        char *out = malloc(alloc_sz);
        if (!out) {
            errno = ENOMEM;
            return NULL;
        }
        memcpy(out, vpath, vlen);
        return out;
    }
    if (size < vlen) {
        errno = ERANGE;
        return NULL;
    }
    memcpy(buf, vpath, vlen);
    return buf;
}

int chdir(const char *path) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path(path, buf, sizeof(buf));
    int rc = real_chdir(tpath);
    /* Host-absolute dirs outside the sysroot must not be rootfs-prefixed. */
    if (rc != 0 && tpath != path && path && path[0] == '/') rc = real_chdir(path);
    return rc;
}

int mkdirat(int dirfd, const char *pathname, mode_t mode) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? translate_path(pathname, buf, sizeof(buf))
                            : pathname;
    return real_mkdirat(dirfd, tpath, mode);
}

int mkdir(const char *pathname, mode_t mode) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path(pathname, buf, sizeof(buf));
    return real_mkdir(tpath, mode);
}

int unlinkat(int dirfd, const char *pathname, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? translate_path(pathname, buf, sizeof(buf))
                            : pathname;
    return real_unlinkat(dirfd, tpath, flags);
}

int unlink(const char *pathname) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path(pathname, buf, sizeof(buf));
    return real_unlink(tpath);
}

int shm_open(const char *name, int oflag, mode_t mode) {
    resolve_syms();
    if (!name || !name[0]) {
        errno = EINVAL;
        return -1;
    }
    while (*name == '/') name++;
    char vpath[PATH_MAX], tbuf[PATH_MAX];
    snprintf(vpath, sizeof(vpath), "/dev/shm/%s", name);
    const char *tpath = translate_path(vpath, tbuf, sizeof(tbuf));
    return real_openat(AT_FDCWD, tpath, oflag | O_CLOEXEC, mode);
}

int shm_unlink(const char *name) {
    resolve_syms();
    if (!name || !name[0]) {
        errno = EINVAL;
        return -1;
    }
    while (*name == '/') name++;
    char vpath[PATH_MAX], tbuf[PATH_MAX];
    snprintf(vpath, sizeof(vpath), "/dev/shm/%s", name);
    const char *tpath = translate_path(vpath, tbuf, sizeof(tbuf));
    return real_unlink(tpath);
}

int rmdir(const char *pathname) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = translate_path(pathname, buf, sizeof(buf));
    return real_rmdir(tpath);
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    resolve_syms();
    char obuf[PATH_MAX], nbuf[PATH_MAX];
    const char *told = (oldpath && oldpath[0] == '/')
                           ? translate_path(oldpath, obuf, sizeof(obuf))
                           : oldpath;
    const char *tnew = (newpath && newpath[0] == '/')
                           ? translate_path(newpath, nbuf, sizeof(nbuf))
                           : newpath;
    return real_renameat(olddirfd, told, newdirfd, tnew);
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    resolve_syms();
    char obuf[PATH_MAX], nbuf[PATH_MAX];
    const char *told = (oldpath && oldpath[0] == '/')
                           ? translate_path(oldpath, obuf, sizeof(obuf))
                           : oldpath;
    const char *tnew = (newpath && newpath[0] == '/')
                           ? translate_path(newpath, nbuf, sizeof(nbuf))
                           : newpath;
    if (real_renameat2) return real_renameat2(olddirfd, told, newdirfd, tnew, flags);
    return (int)real_syscall(SYS_renameat2, olddirfd, told, newdirfd, tnew, flags);
}

int rename(const char *oldpath, const char *newpath) {
    resolve_syms();
    char obuf[PATH_MAX], nbuf[PATH_MAX];
    const char *told = translate_path(oldpath, obuf, sizeof(obuf));
    const char *tnew = translate_path(newpath, nbuf, sizeof(nbuf));
    return real_rename(told, tnew);
}

static void sync_temp_suffix(char *orig, const char *translated) {
    size_t olen = strlen(orig);
    size_t tlen = strlen(translated);
    if (olen >= 6 && tlen >= 6) {
        /* Copy back the randomized suffix/filename tail of same length */
        size_t copy_len = olen < tlen ? olen : tlen;
        /* Only copy the randomized XXXXXX+suffix portion from the end */
        const char *slash_o = strrchr(orig, '/');
        const char *slash_t = strrchr(translated, '/');
        if (slash_o && slash_t && strlen(slash_o) == strlen(slash_t)) {
            memcpy((char *)slash_o, slash_t, strlen(slash_o));
        } else if (copy_len >= 6) {
            memcpy(orig + olen - 6, translated + tlen - 6, 6);
        }
    }
}

int mkstemp(char *tmpl) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemp(tmpl);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkstemp(mut);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

int mkstemp64(char *tmpl) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemp64 ? real_mkstemp64(tmpl) : real_mkstemp(tmpl);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkstemp64 ? real_mkstemp64(mut) : real_mkstemp(mut);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

int mkstemps(char *tmpl, int suffixlen) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemps(tmpl, suffixlen);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkstemps(mut, suffixlen);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

int mkstemps64(char *tmpl, int suffixlen) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemps64 ? real_mkstemps64(tmpl, suffixlen) : real_mkstemps(tmpl, suffixlen);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkstemps64 ? real_mkstemps64(mut, suffixlen) : real_mkstemps(mut, suffixlen);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

int mkostemp(char *tmpl, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkostemp(tmpl, flags);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkostemp(mut, flags);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

int mkostemp64(char *tmpl, int flags) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkostemp64 ? real_mkostemp64(tmpl, flags) : real_mkostemp(tmpl, flags);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    int fd = real_mkostemp64 ? real_mkostemp64(mut, flags) : real_mkostemp(mut, flags);
    if (fd >= 0) sync_temp_suffix(tmpl, mut);
    return fd;
}

char *mkdtemp(char *tmpl) {
    resolve_syms();
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkdtemp(tmpl);
    char mut[PATH_MAX];
    snprintf(mut, sizeof(mut), "%s", tp);
    char *res = real_mkdtemp(mut);
    if (!res) return NULL;
    sync_temp_suffix(tmpl, mut);
    return tmpl;
}


/* ============================================================================
 * Legacy glibc stat ABI compatibility (__xstat family).
 * Older-ABI objects (and Qt/quickshell/kitty builds) bind to the versioned
 * stat symbols instead of stat/lstat/fstatat. Route them through the same
 * sysroot translation + symlink-following as the modern entry points so
 * guest-absolute symlinks (e.g. /usr/bin/qs -> /usr/bin/quickshell) resolve
 * against <ALW_LD_FAST_ROOT>, not the host root.
 * ============================================================================ */
#define _ALW_STAT_VER_LINUX 0

int __xstat(int ver, const char *pathname, struct stat *statbuf) {
    (void)ver;
    return stat(pathname, statbuf);
}
int __lxstat(int ver, const char *pathname, struct stat *statbuf) {
    (void)ver;
    return lstat(pathname, statbuf);
}
int __fxstat(int ver, int fd, struct stat *statbuf) {
    (void)ver;
    return fstat(fd, statbuf);
}
int __fxstatat(int ver, int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    (void)ver;
    return fstatat(dirfd, pathname, statbuf, flags);
}
int __xstat64(int ver, const char *pathname, struct stat64 *statbuf) {
    (void)ver;
    return stat64(pathname, statbuf);
}
int __lxstat64(int ver, const char *pathname, struct stat64 *statbuf) {
    (void)ver;
    return lstat64(pathname, statbuf);
}
int __fxstat64(int ver, int fd, struct stat64 *statbuf) {
    (void)ver;
    return fstat64(fd, statbuf);
}
int __fxstatat64(int ver, int dirfd, const char *pathname, struct stat64 *statbuf, int flags) {
    (void)ver;
    return fstatat64(dirfd, pathname, statbuf, flags);
}
