#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef MAX_SYMLINK_DEPTH
#define MAX_SYMLINK_DEPTH 40
#endif

#define ALW_VFS_MAGIC 0x41564653u /* "AVFS" */
#define ALW_WAL_SET   1u
#define ALW_WAL_DEL   2u
#define LUT_BUCKETS   4096u

typedef struct LutEntry {
    char *link_path;
    char *target;
    size_t target_len;
    struct LutEntry *next;
} LutEntry;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t op;
    uint16_t link_len;
    uint16_t target_len;
} WalHeader;

static pthread_mutex_t g_vfs_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_initialized = 0;
static __thread int g_in_hook = 0;

static LutEntry *g_buckets[LUT_BUCKETS];
static char g_db_path[PATH_MAX] = "";
static int g_wal_fd = -1;

#define MAX_PREFIXES 16
static char g_prefixes[MAX_PREFIXES][PATH_MAX];
static size_t g_prefix_lens[MAX_PREFIXES];
static int g_num_prefixes = 0;

static int (*real_openat)(int, const char *, int, ...) = NULL;
static int (*real_symlinkat)(const char *, int, const char *) = NULL;
static ssize_t (*real_readlinkat)(int, const char *, char *, size_t) = NULL;
static int (*real_fstatat)(int, const char *, struct stat *, int) = NULL;
static int (*real_unlinkat)(int, const char *, int) = NULL;
static int (*real_renameat2)(int, const char *, int, const char *, unsigned int) = NULL;
static int (*real_renameat)(int, const char *, int, const char *) = NULL;
static int (*real_faccessat)(int, const char *, int, int) = NULL;
#ifdef __NR_statx
static int (*real_statx)(int, const char *, int, unsigned int, struct statx *) = NULL;
#endif

static uint64_t fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static void resolve_real_syms(void) {
    if (!real_openat) real_openat = dlsym(RTLD_NEXT, "openat");
    if (!real_symlinkat) real_symlinkat = dlsym(RTLD_NEXT, "symlinkat");
    if (!real_readlinkat) real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    if (!real_fstatat) real_fstatat = dlsym(RTLD_NEXT, "fstatat");
    if (!real_unlinkat) real_unlinkat = dlsym(RTLD_NEXT, "unlinkat");
    if (!real_renameat2) real_renameat2 = dlsym(RTLD_NEXT, "renameat2");
    if (!real_renameat) real_renameat = dlsym(RTLD_NEXT, "renameat");
    if (!real_faccessat) real_faccessat = dlsym(RTLD_NEXT, "faccessat");
#ifdef __NR_statx
    if (!real_statx) real_statx = dlsym(RTLD_NEXT, "statx");
#endif
}

static void lut_set_locked(const char *link_path, const char *target) {
    uint32_t idx = (uint32_t)(fnv1a(link_path) & (LUT_BUCKETS - 1u));
    LutEntry *cur = g_buckets[idx];
    while (cur) {
        if (strcmp(cur->link_path, link_path) == 0) {
            char *nt = strdup(target);
            if (!nt) return;
            free(cur->target);
            cur->target = nt;
            cur->target_len = strlen(nt);
            return;
        }
        cur = cur->next;
    }
    LutEntry *e = calloc(1, sizeof(LutEntry));
    if (!e) return;
    e->link_path = strdup(link_path);
    e->target = strdup(target);
    if (!e->link_path || !e->target) {
        free(e->link_path);
        free(e->target);
        free(e);
        return;
    }
    e->target_len = strlen(e->target);
    e->next = g_buckets[idx];
    g_buckets[idx] = e;
}

static void lut_del_locked(const char *link_path) {
    uint32_t idx = (uint32_t)(fnv1a(link_path) & (LUT_BUCKETS - 1u));
    LutEntry **pp = &g_buckets[idx];
    while (*pp) {
        LutEntry *cur = *pp;
        if (strcmp(cur->link_path, link_path) == 0) {
            *pp = cur->next;
            free(cur->link_path);
            free(cur->target);
            free(cur);
            return;
        }
        pp = &cur->next;
    }
}

static const char *lut_get_locked(const char *link_path, size_t *out_len) {
    uint32_t idx = (uint32_t)(fnv1a(link_path) & (LUT_BUCKETS - 1u));
    LutEntry *cur = g_buckets[idx];
    while (cur) {
        if (strcmp(cur->link_path, link_path) == 0) {
            if (out_len) *out_len = cur->target_len;
            return cur->target;
        }
        cur = cur->next;
    }
    return NULL;
}

static void mkdir_p_raw(const char *dir) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            syscall(SYS_mkdirat, AT_FDCWD, tmp, 0755);
            *p = '/';
        }
    }
    syscall(SYS_mkdirat, AT_FDCWD, tmp, 0755);
}

static void wal_replay_locked(int fd) {
    WalHeader hdr;
    for (;;) {
        ssize_t r = read(fd, &hdr, sizeof(hdr));
        if (r != (ssize_t)sizeof(hdr)) break;
        if (hdr.magic != ALW_VFS_MAGIC || hdr.link_len == 0 || hdr.link_len >= PATH_MAX ||
            hdr.target_len >= PATH_MAX) {
            break;
        }
        char lbuf[PATH_MAX];
        char tbuf[PATH_MAX];
        if (read(fd, lbuf, hdr.link_len) != (ssize_t)hdr.link_len) break;
        lbuf[hdr.link_len] = '\0';
        if (hdr.target_len > 0) {
            if (read(fd, tbuf, hdr.target_len) != (ssize_t)hdr.target_len) break;
        }
        tbuf[hdr.target_len] = '\0';
        if (hdr.op == ALW_WAL_SET) {
            lut_set_locked(lbuf, tbuf);
        } else if (hdr.op == ALW_WAL_DEL) {
            lut_del_locked(lbuf);
        }
    }
}

static void wal_append_locked(uint8_t op, const char *link_path, const char *target) {
    if (g_wal_fd < 0) return;
    size_t llen = strlen(link_path);
    size_t tlen = target ? strlen(target) : 0;
    if (llen == 0 || llen >= PATH_MAX || tlen >= PATH_MAX) return;
    WalHeader hdr;
    hdr.magic = ALW_VFS_MAGIC;
    hdr.op = op;
    hdr.link_len = (uint16_t)llen;
    hdr.target_len = (uint16_t)tlen;
    (void)write(g_wal_fd, &hdr, sizeof(hdr));
    (void)write(g_wal_fd, link_path, llen);
    if (tlen > 0) (void)write(g_wal_fd, target, tlen);
}

static void parse_prefixes(const char *env_val) {
    g_num_prefixes = 0;
    const char *src = (env_val && env_val[0]) ? env_val : "/sdcard:/storage/emulated/0";
    char copy[PATH_MAX * 2];
    snprintf(copy, sizeof(copy), "%s", src);
    char *save = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok && g_num_prefixes < MAX_PREFIXES;
         tok = strtok_r(NULL, ":", &save)) {
        size_t len = strlen(tok);
        while (len > 1 && tok[len - 1] == '/') tok[--len] = '\0';
        if (len > 0 && tok[0] == '/') {
            snprintf(g_prefixes[g_num_prefixes], PATH_MAX, "%s", tok);
            g_prefix_lens[g_num_prefixes] = len;
            g_num_prefixes++;
        }
    }
}

static void ensure_init(void) {
    if (__builtin_expect(g_initialized, 1)) return;
    pthread_mutex_lock(&g_vfs_lock);
    if (!g_initialized) {
        resolve_real_syms();
        parse_prefixes(getenv("ALW_VFS_PREFIXES"));
        const char *db_env = getenv("ALW_VFS_DB");
        if (db_env && db_env[0]) {
            snprintf(g_db_path, sizeof(g_db_path), "%s", db_env);
        } else {
            const char *fakefs = getenv("ALW_LD_FAST_FAKEFS");
            if (fakefs && fakefs[0]) {
                snprintf(g_db_path, sizeof(g_db_path), "%s/vfs/symlinks.wal", fakefs);
            } else {
                snprintf(g_db_path, sizeof(g_db_path), "/opt/alw/vfs/symlinks.wal");
            }
        }
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", g_db_path);
        char *slash = strrchr(parent, '/');
        if (slash && slash != parent) {
            *slash = '\0';
            mkdir_p_raw(parent);
        }
        g_wal_fd = (int)syscall(SYS_openat, AT_FDCWD, g_db_path,
                                O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (g_wal_fd >= 0) {
            (void)lseek(g_wal_fd, 0, SEEK_SET);
            wal_replay_locked(g_wal_fd);
            (void)lseek(g_wal_fd, 0, SEEK_END);
        }
        g_initialized = 1;
    }
    pthread_mutex_unlock(&g_vfs_lock);
}

static int normalize_path(int dirfd, const char *path, char *out, size_t outsz) {
    if (!path || !path[0]) return -1;
    char raw[PATH_MAX];
    if (path[0] == '/') {
        snprintf(raw, sizeof(raw), "%s", path);
    } else {
        char base[PATH_MAX];
        if (dirfd == AT_FDCWD) {
            if (!getcwd(base, sizeof(base))) return -1;
        } else {
            char fdproc[64];
            snprintf(fdproc, sizeof(fdproc), "/proc/self/fd/%d", dirfd);
            ssize_t n = (ssize_t)syscall(SYS_readlinkat, AT_FDCWD, fdproc, base, sizeof(base) - 1);
            if (n <= 0) return -1;
            base[n] = '\0';
        }
        snprintf(raw, sizeof(raw), "%s/%s", base, path);
    }

    char *segs[256];
    int nsegs = 0;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", raw);
    char *save = NULL;
    for (char *tok = strtok_r(tmp, "/", &save); tok; tok = strtok_r(NULL, "/", &save)) {
        if (strcmp(tok, ".") == 0) continue;
        if (strcmp(tok, "..") == 0) {
            if (nsegs > 0) nsegs--;
            continue;
        }
        if (nsegs < 256) segs[nsegs++] = tok;
    }

    size_t pos = 0;
    if (nsegs == 0) {
        if (outsz < 2) return -1;
        out[0] = '/';
        out[1] = '\0';
        return 0;
    }
    for (int i = 0; i < nsegs; i++) {
        size_t slen = strlen(segs[i]);
        if (pos + 1 + slen >= outsz) return -1;
        out[pos++] = '/';
        memcpy(out + pos, segs[i], slen);
        pos += slen;
    }
    out[pos] = '\0';
    return 0;
}

static int is_fuse_path(const char *norm_path) {
    for (int i = 0; i < g_num_prefixes; i++) {
        size_t plen = g_prefix_lens[i];
        if (strncmp(norm_path, g_prefixes[i], plen) == 0 &&
            (norm_path[plen] == '\0' || norm_path[plen] == '/')) {
            return 1;
        }
    }
    return 0;
}

/* Resolve virtual symlinks iteratively (up to MAX_SYMLINK_DEPTH).
 * Returns 1 if any virtual symlink was resolved (result in `out`),
 * 0 if unchanged, or -1 with errno=ELOOP on cycle/depth overflow. */
static int resolve_virtual_symlinks(const char *norm_path, char *out, size_t outsz) {
    char cur[PATH_MAX];
    snprintf(cur, sizeof(cur), "%s", norm_path);
    int changed = 0;

    for (int depth = 0; depth <= MAX_SYMLINK_DEPTH; depth++) {
        if (!is_fuse_path(cur)) break;
        pthread_mutex_lock(&g_vfs_lock);
        size_t tlen = 0;
        const char *target = lut_get_locked(cur, &tlen);
        char target_copy[PATH_MAX];
        if (target) snprintf(target_copy, sizeof(target_copy), "%s", target);
        pthread_mutex_unlock(&g_vfs_lock);

        if (!target) break;
        if (depth == MAX_SYMLINK_DEPTH) {
            errno = ELOOP;
            return -1;
        }
        changed = 1;
        if (target_copy[0] == '/') {
            if (normalize_path(AT_FDCWD, target_copy, cur, sizeof(cur)) != 0) break;
        } else {
            char parent[PATH_MAX];
            snprintf(parent, sizeof(parent), "%s", cur);
            char *slash = strrchr(parent, '/');
            if (slash && slash != parent) *slash = '\0';
            else strcpy(parent, "/");
            char joined[PATH_MAX];
            snprintf(joined, sizeof(joined), "%s/%s", parent, target_copy);
            if (normalize_path(AT_FDCWD, joined, cur, sizeof(cur)) != 0) break;
        }
    }
    if (changed) snprintf(out, outsz, "%s", cur);
    return changed;
}

int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    ensure_init();
    if (g_in_hook || !target || !linkpath) {
        return real_symlinkat ? real_symlinkat(target, newdirfd, linkpath) : -1;
    }
    char norm[PATH_MAX];
    if (normalize_path(newdirfd, linkpath, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
        g_in_hook = 1;
        int fd = real_openat ? real_openat(AT_FDCWD, norm, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)
                             : (int)syscall(SYS_openat, AT_FDCWD, norm, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        g_in_hook = 0;
        if (fd < 0) return -1;
        close(fd);
        pthread_mutex_lock(&g_vfs_lock);
        lut_set_locked(norm, target);
        wal_append_locked(ALW_WAL_SET, norm, target);
        pthread_mutex_unlock(&g_vfs_lock);
        errno = 0;
        return 0;
    }
    return real_symlinkat ? real_symlinkat(target, newdirfd, linkpath) : -1;
}

int symlink(const char *target, const char *linkpath) {
    return symlinkat(target, AT_FDCWD, linkpath);
}

ssize_t readlinkat(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
    ensure_init();
    if (!g_in_hook && pathname) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            pthread_mutex_lock(&g_vfs_lock);
            size_t tlen = 0;
            const char *target = lut_get_locked(norm, &tlen);
            if (target && buf) {
                size_t copy = tlen < bufsiz ? tlen : bufsiz;
                memcpy(buf, target, copy);
                pthread_mutex_unlock(&g_vfs_lock);
                return (ssize_t)copy;
            }
            pthread_mutex_unlock(&g_vfs_lock);
        }
    }
    return real_readlinkat ? real_readlinkat(dirfd, pathname, buf, bufsiz) : -1;
}

ssize_t readlink(const char *pathname, char *buf, size_t bufsiz) {
    return readlinkat(AT_FDCWD, pathname, buf, bufsiz);
}

ssize_t __readlink_chk(const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    (void)buflen;
    return readlinkat(AT_FDCWD, pathname, buf, bufsiz);
}

ssize_t __readlinkat_chk(int dirfd, const char *pathname, char *buf, size_t bufsiz, size_t buflen) {
    (void)buflen;
    return readlinkat(dirfd, pathname, buf, bufsiz);
}

int fstatat(int dirfd, const char *pathname, struct stat *statbuf, int flags) {
    ensure_init();
    if (!g_in_hook && pathname && !(flags & AT_EMPTY_PATH)) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            if (flags & AT_SYMLINK_NOFOLLOW) {
                pthread_mutex_lock(&g_vfs_lock);
                size_t tlen = 0;
                int found = (lut_get_locked(norm, &tlen) != NULL);
                pthread_mutex_unlock(&g_vfs_lock);
                if (found) {
                    int rc = real_fstatat ? real_fstatat(dirfd, pathname, statbuf, flags) : -1;
                    if (rc == 0 && statbuf) {
                        statbuf->st_mode = (statbuf->st_mode & ~(mode_t)S_IFMT) | S_IFLNK | 0777;
                        statbuf->st_size = (off_t)tlen;
                    }
                    return rc;
                }
            } else {
                char resolved[PATH_MAX];
                int r = resolve_virtual_symlinks(norm, resolved, sizeof(resolved));
                if (r < 0) return -1;
                if (r > 0) {
                    return real_fstatat ? real_fstatat(AT_FDCWD, resolved, statbuf, flags) : -1;
                }
            }
        }
    }
    return real_fstatat ? real_fstatat(dirfd, pathname, statbuf, flags) : -1;
}

int fstatat64(int dirfd, const char *pathname, struct stat64 *statbuf, int flags) {
    return fstatat(dirfd, pathname, (struct stat *)statbuf, flags);
}

int lstat(const char *pathname, struct stat *statbuf) {
    return fstatat(AT_FDCWD, pathname, statbuf, AT_SYMLINK_NOFOLLOW);
}

int lstat64(const char *pathname, struct stat64 *statbuf) {
    return fstatat(AT_FDCWD, pathname, (struct stat *)statbuf, AT_SYMLINK_NOFOLLOW);
}

int stat(const char *pathname, struct stat *statbuf) {
    return fstatat(AT_FDCWD, pathname, statbuf, 0);
}

int stat64(const char *pathname, struct stat64 *statbuf) {
    return fstatat(AT_FDCWD, pathname, (struct stat *)statbuf, 0);
}

#ifdef __NR_statx
int statx(int dirfd, const char *pathname, int flags, unsigned int mask, struct statx *statxbuf) {
    ensure_init();
    if (!g_in_hook && pathname && !(flags & AT_EMPTY_PATH)) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            if (flags & AT_SYMLINK_NOFOLLOW) {
                pthread_mutex_lock(&g_vfs_lock);
                size_t tlen = 0;
                int found = (lut_get_locked(norm, &tlen) != NULL);
                pthread_mutex_unlock(&g_vfs_lock);
                if (found) {
                    int rc = real_statx ? real_statx(dirfd, pathname, flags, mask, statxbuf)
                                        : (int)syscall(SYS_statx, dirfd, pathname, flags, mask, statxbuf);
                    if (rc == 0 && statxbuf) {
                        statxbuf->stx_mode = (uint16_t)((statxbuf->stx_mode & ~S_IFMT) | S_IFLNK | 0777);
                        statxbuf->stx_size = (uint64_t)tlen;
                    }
                    return rc;
                }
            } else {
                char resolved[PATH_MAX];
                int r = resolve_virtual_symlinks(norm, resolved, sizeof(resolved));
                if (r < 0) return -1;
                if (r > 0) {
                    return real_statx ? real_statx(AT_FDCWD, resolved, flags, mask, statxbuf)
                                      : (int)syscall(SYS_statx, AT_FDCWD, resolved, flags, mask, statxbuf);
                }
            }
        }
    }
    return real_statx ? real_statx(dirfd, pathname, flags, mask, statxbuf)
                      : (int)syscall(SYS_statx, dirfd, pathname, flags, mask, statxbuf);
}
#endif

int openat(int dirfd, const char *pathname, int flags, ...) {
    ensure_init();
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    const char *eff = pathname;
    int eff_dirfd = dirfd;
    char resolved[PATH_MAX];
    if (!g_in_hook && pathname && !(flags & O_NOFOLLOW)) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            int r = resolve_virtual_symlinks(norm, resolved, sizeof(resolved));
            if (r < 0) return -1;
            if (r > 0) {
                eff = resolved;
                eff_dirfd = AT_FDCWD;
            }
        }
    }
    return real_openat ? real_openat(eff_dirfd, eff, flags, mode)
                       : (int)syscall(SYS_openat, eff_dirfd, eff, flags, mode);
}

int openat64(int dirfd, const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return openat(dirfd, pathname, flags, mode);
}

int open(const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return openat(AT_FDCWD, pathname, flags, mode);
}

int open64(const char *pathname, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    return openat(AT_FDCWD, pathname, flags, mode);
}

int faccessat(int dirfd, const char *pathname, int mode, int flags) {
    ensure_init();
    if (!g_in_hook && pathname && !(flags & AT_SYMLINK_NOFOLLOW)) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            char resolved[PATH_MAX];
            int r = resolve_virtual_symlinks(norm, resolved, sizeof(resolved));
            if (r < 0) return -1;
            if (r > 0) {
                return real_faccessat ? real_faccessat(AT_FDCWD, resolved, mode, flags) : -1;
            }
        }
    }
    return real_faccessat ? real_faccessat(dirfd, pathname, mode, flags) : -1;
}

int access(const char *pathname, int mode) {
    return faccessat(AT_FDCWD, pathname, mode, 0);
}

int unlinkat(int dirfd, const char *pathname, int flags) {
    ensure_init();
    if (!g_in_hook && pathname && !(flags & AT_REMOVEDIR)) {
        char norm[PATH_MAX];
        if (normalize_path(dirfd, pathname, norm, sizeof(norm)) == 0 && is_fuse_path(norm)) {
            pthread_mutex_lock(&g_vfs_lock);
            if (lut_get_locked(norm, NULL)) {
                lut_del_locked(norm);
                wal_append_locked(ALW_WAL_DEL, norm, NULL);
            }
            pthread_mutex_unlock(&g_vfs_lock);
        }
    }
    return real_unlinkat ? real_unlinkat(dirfd, pathname, flags) : -1;
}

int unlink(const char *pathname) {
    return unlinkat(AT_FDCWD, pathname, 0);
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath,
              unsigned int flags) {
    ensure_init();
    int rc = real_renameat2
                 ? real_renameat2(olddirfd, oldpath, newdirfd, newpath, flags)
                 : (real_renameat && flags == 0
                        ? real_renameat(olddirfd, oldpath, newdirfd, newpath)
                        : (int)syscall(SYS_renameat2, olddirfd, oldpath, newdirfd, newpath, flags));
    if (rc == 0 && !g_in_hook && oldpath && newpath) {
        char old_norm[PATH_MAX], new_norm[PATH_MAX];
        if (normalize_path(olddirfd, oldpath, old_norm, sizeof(old_norm)) == 0 &&
            normalize_path(newdirfd, newpath, new_norm, sizeof(new_norm)) == 0) {
            pthread_mutex_lock(&g_vfs_lock);
            const char *t = is_fuse_path(old_norm) ? lut_get_locked(old_norm, NULL) : NULL;
            char tcopy[PATH_MAX];
            int had_old = 0;
            if (t) {
                snprintf(tcopy, sizeof(tcopy), "%s", t);
                had_old = 1;
            }
            if (had_old) {
                lut_del_locked(old_norm);
                wal_append_locked(ALW_WAL_DEL, old_norm, NULL);
                if (is_fuse_path(new_norm)) {
                    lut_set_locked(new_norm, tcopy);
                    wal_append_locked(ALW_WAL_SET, new_norm, tcopy);
                }
            } else if (is_fuse_path(new_norm) && lut_get_locked(new_norm, NULL)) {
                lut_del_locked(new_norm);
                wal_append_locked(ALW_WAL_DEL, new_norm, NULL);
            }
            pthread_mutex_unlock(&g_vfs_lock);
        }
    }
    return rc;
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    return renameat2(olddirfd, oldpath, newdirfd, newpath, 0);
}

int rename(const char *oldpath, const char *newpath) {
    return renameat2(AT_FDCWD, oldpath, AT_FDCWD, newpath, 0);
}
