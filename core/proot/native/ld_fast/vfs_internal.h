#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/capability.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <mntent.h>
#include <pthread.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <ucontext.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/fsuid.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>

#ifndef PR_SET_SECCOMP
#define PR_SET_SECCOMP 22
#endif

#ifndef AT_FDCWD
#define AT_FDCWD -100
#endif

/* TASK-058 Phase 2: seccomp SIGSYS disambiguation contract. The RET_TRAP
 * filter bakes this magic into the low 16 data bits; the kernel delivers it
 * as siginfo_t.si_errno with si_code == SYS_SECCOMP (host-verified
 * 2026-12-09, x86_64 testbed — the mechanism is kernel-version stable).
 * SIGSYS without the magic keeps the historical -ENOSYS behavior (Android
 * Zygote domain blocks). */
#define VFS_TRAP_MAGIC 0x5646
#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1 /* asm-generic/siginfo.h si_code for seccomp SIGSYS */
#endif

/* TASK-057 Phase 1: namespace flags stripped from clone()/clone3 before the
 * kernel sees them — the Android app domain cannot create namespaces, and
 * unmasked clones die with SIGSYS/EPERM (Chromium-class sandboxed children).
 * Mirrors the libnosandbox.c masking set (RiceShimGenerator.kt). <sched.h>
 * provides these under _GNU_SOURCE; the #ifndef fallbacks keep the header
 * self-sufficient on exotic libcs. */
#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWNS
#define CLONE_NEWNS 0x00020000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif
#ifndef CLONE_NEWNET
#define CLONE_NEWNET 0x40000000
#endif
#ifndef CLONE_NEWIPC
#define CLONE_NEWIPC 0x08000000
#endif
#ifndef CLONE_NEWUTS
#define CLONE_NEWUTS 0x04000000
#endif
#ifndef CLONE_NEWCGROUP
#define CLONE_NEWCGROUP 0x02000000
#endif
#define ALW_CLONE_NEW_MASK \
    (CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | \
     CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP)

/* ============================================================================
 * Configuration & In-Memory Prefix Mount Table
 * ============================================================================ */

/* TASK-054: 32 was one short — the LD_FAST overlay registers ~36 entries on
 * this device (runtime sockets, FakeFS overlays, conditional synthetic /proc
 * nodes, /proc/bus/pci, /dev/dri, /sys overlays + the passthrough tail), so
 * the /data, /system, /vendor and /apex passthrough entries were silently
 * dropped and host /data/... paths got rootfs-prefixed (ENOENT). 64 leaves
 * headroom. */
#define MAX_MOUNTS 64

typedef enum {
    MOUNT_REWRITE = 0,
    MOUNT_PASSTHROUGH = 1
} mount_kind_t;

typedef struct {
    char guest_prefix[256];
    size_t guest_len;
    char host_prefix[PATH_MAX];
    size_t host_len;
    mount_kind_t kind;
} mount_entry_t;

static inline long raw_syscall6(long n, long a0, long a1, long a2, long a3, long a4, long a5) {
#ifdef __aarch64__
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ __volatile__("svc #0"
                         : "+r"(x0)
                         : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                         : "memory");
    if ((unsigned long)x0 >= (unsigned long)(-4095L)) {
        errno = (int)(-x0);
        return -1;
    }
    return x0;
#else
    (void)n; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    errno = ENOSYS;
    return -1;
#endif
}

#define DRI_GUEST_PATH  "/dev/dri/renderD128"
#define DRI_DEV_MAJOR   226
#define DRI_DEV_MINOR   128
#define MAX_TRACKED_FDS 1024
#define MAX_DRI_BOS     256

/* Shared state across vfs_*.c compilation units */
extern char g_profile_root[PATH_MAX];
extern char g_fakefs_root[PATH_MAX];
extern char g_runtime_dir[PATH_MAX];
extern char g_ld_path[PATH_MAX];
extern char g_libpath[PATH_MAX * 4];
extern char g_proot_path[PATH_MAX];
extern char g_preload_path[PATH_MAX];
extern char g_self_exe_virtual[PATH_MAX];

extern size_t g_profile_root_len;
extern mount_entry_t g_mounts[MAX_MOUNTS];
extern size_t g_num_mounts;
extern bool g_initialized;
extern pthread_mutex_t g_init_lock;
extern __thread bool g_in_init;

/* Original libc function pointers */
extern long (*real_syscall)(long, ...);
extern int (*real_open)(const char *, int, ...);
extern int (*real_open64)(const char *, int, ...);
extern int (*real_openat)(int, const char *, int, ...);
extern int (*real_openat64)(int, const char *, int, ...);
extern FILE *(*real_fopen)(const char *, const char *);
extern FILE *(*real_fopen64)(const char *, const char *);
extern FILE *(*real_freopen)(const char *, const char *, FILE *);
extern FILE *(*real_freopen64)(const char *, const char *, FILE *);
extern FILE *(*real_setmntent)(const char *, const char *);
extern FILE *(*real_fdopen)(int, const char *);
extern DIR *(*real_opendir)(const char *);
extern DIR *(*real_fdopendir)(int);
extern struct dirent *(*real_readdir)(DIR *);
extern struct dirent64 *(*real_readdir64)(DIR *);
extern int (*real_scandir)(const char *, struct dirent ***,
                           int (*)(const struct dirent *),
                           int (*)(const struct dirent **, const struct dirent **));
extern int (*real_scandir64)(const char *, struct dirent64 ***,
                             int (*)(const struct dirent64 *),
                             int (*)(const struct dirent64 **, const struct dirent64 **));
extern void *(*real_dlopen)(const char *, int);
extern char *(*real_realpath)(const char *, char *);
extern char *(*real_canonicalize_file_name)(const char *);
extern int (*real_newfstatat)(int, const char *, struct stat *, int);
extern int (*real_fstatat)(int, const char *, struct stat *, int);
extern int (*real_fstatat64)(int, const char *, struct stat64 *, int);
extern int (*real_statx)(int, const char *, int, unsigned int, struct statx *);
extern int (*real_faccessat)(int, const char *, int, int);
extern int (*real_faccessat2)(int, const char *, int, int);
extern int (*real_access)(const char *, int);
extern ssize_t (*real_readlink)(const char *, char *, size_t);
extern ssize_t (*real_readlinkat)(int, const char *, char *, size_t);
extern char *(*real_getcwd)(char *, size_t);
extern int (*real_chdir)(const char *);
extern int (*real_mkdirat)(int, const char *, mode_t);
extern int (*real_mkdir)(const char *, mode_t);
extern int (*real_unlinkat)(int, const char *, int);
extern int (*real_unlink)(const char *);
extern int (*real_rmdir)(const char *);
extern int (*real_truncate)(const char *, off_t);
extern int (*real_inotify_add_watch)(int, const char *, uint32_t);
extern int (*real_renameat)(int, const char *, int, const char *);
extern int (*real_renameat2)(int, const char *, int, const char *, unsigned int);
extern int (*real_rename)(const char *, const char *);
extern int (*real_mkstemp)(char *);
extern int (*real_mkstemp64)(char *);
extern int (*real_mkstemps)(char *, int);
extern int (*real_mkstemps64)(char *, int);
extern int (*real_mkostemp)(char *, int);
extern int (*real_mkostemp64)(char *, int);
extern char *(*real_mkdtemp)(char *);
extern int (*real_bind)(int, const struct sockaddr *, socklen_t);
extern int (*real_connect)(int, const struct sockaddr *, socklen_t);
extern int (*real_getsockname)(int, struct sockaddr *, socklen_t *);
extern int (*real_getpeername)(int, struct sockaddr *, socklen_t *);
extern ssize_t (*real_sendmsg)(int, const struct msghdr *, int);
extern int (*real_getsockopt)(int, int, int, void *, socklen_t *);
extern ssize_t (*real_sendto)(int, const void *, size_t, int, const struct sockaddr *, socklen_t);
extern int (*real_socket)(int, int, int);
extern ssize_t (*real_recvfrom)(int, void *, size_t, int, const struct sockaddr *, socklen_t *);
extern int (*real_getaddrinfo)(const char *, const char *, const struct addrinfo *, struct addrinfo **);
extern void (*real_freeaddrinfo)(struct addrinfo *);
extern int (*real_gethostbyname_r)(const char *, struct hostent *, char *, size_t, struct hostent **, int *);
extern int (*real_gethostbyname2_r)(const char *, int, struct hostent *, char *, size_t, struct hostent **, int *);
extern struct hostent *(*real_gethostbyname)(const char *);
extern struct hostent *(*real_gethostbyname2)(const char *, int);
extern int (*real_prctl)(int, ...);
extern int (*real_clone)(int (*)(void *), void *, int, void *, ...);
extern int (*real_capset)(cap_user_header_t, const cap_user_data_t);
extern int (*real_sigaction)(int, const struct sigaction *, struct sigaction *);
typedef void (*alw_sighandler_t)(int);
extern alw_sighandler_t (*real_signal)(int, alw_sighandler_t);
extern int (*real_sigprocmask)(int, const sigset_t *, sigset_t *);
extern int (*real_pthread_sigmask)(int, const sigset_t *, sigset_t *);
extern int (*real_getpwuid_r)(uid_t, struct passwd *, char *, size_t, struct passwd **);
extern int (*real_fstat)(int, struct stat *);
extern int (*real_fstat64)(int, struct stat64 *);
extern int (*real_statvfs)(const char *, struct statvfs *);
extern int (*real_statvfs64)(const char *, struct statvfs *);
extern int (*real_statfs)(const char *, struct statfs *);
extern int (*real_statfs64)(const char *, struct statfs *);
extern int (*real_ioctl)(int, unsigned long, ...);
extern void *(*real_mmap)(void *, size_t, int, int, int, off_t);
extern void *(*real_mmap64)(void *, size_t, int, int, int, off64_t);
extern int (*real_close)(int);
extern int (*real_dup)(int);
extern int (*real_dup2)(int, int);
extern int (*real_dup3)(int, int, int);
extern int (*real_fcntl)(int, int, ...);
extern int (*real_fcntl64)(int, int, ...);
extern int (*real_execve)(const char *, char *const[], char *const[]);
extern int (*real_posix_spawn)(pid_t *, const char *,
                               const posix_spawn_file_actions_t *,
                               const posix_spawnattr_t *,
                               char *const[], char *const[]);
extern int (*real_posix_spawnp)(pid_t *, const char *,
                                const posix_spawn_file_actions_t *,
                                const posix_spawnattr_t *,
                                char *const[], char *const[]);

/* Cross-module helpers */
void vfs_preload_init(void);
void resolve_syms(void);
void add_mount(const char *guest_prefix, const char *host_prefix, mount_kind_t kind);
bool prefix_match(const char *path, const char *prefix, size_t plen);
const char *translate_path(const char *path, char *buf, size_t bufsz);
void resolve_host_symlink(const char *host_path, char *out, size_t outsz);
const char *translate_path_follow(const char *path, char *buf, size_t bufsz);
void reverse_translate_path(const char *host_path, char *out, size_t outsz);
bool is_proc_self_exe(const char *path);
/* TASK-057: true for /proc/{self,<pid>}/fd[/<n>] and /proc/{self,<pid>}/cwd —
 * readlink targets whose kernel-resolved value is a HOST path needing
 * reverse translation (path-leak guard). */
bool is_proc_fd_or_cwd_path(const char *path);
ssize_t handle_proc_self_exe(int dirfd, const char *pathname, char *buf, size_t bufsiz);

/* TASK-058: alternate app-tree spellings cached by vfs_core.c init
 * (/data/user/0 <-> /data/data) — needed by the SIGSYS dispatcher's
 * async-safe reverse translation (see alw_alt_app_spelling). */
extern char g_profile_root_alt[PATH_MAX];
extern char g_fakefs_root_alt[PATH_MAX];

/* TASK-058 Phase 2: selective seccomp RET_TRAP -> SIGSYS (vfs_seccomp.c).
 * true once the filter is installed AND active (env gate + install success);
 * the SIGSYS handler dispatches on it plus the si_errno magic. */
extern bool g_vfs_seccomp_active;

/* Raw aarch64 syscall helper: inline asm `svc #0` (x8 = nr, x0-x5 = args),
 * __attribute__((noinline)) so the IP stays inside libvfs_preload.so's
 * PT_LOAD range (the BPF filter's IP-bypass depends on it). Unlike the
 * raw_syscall6() static inline above, this returns the RAW kernel result
 * (negative errno in x0 on failure, no errno conversion) — the SIGSYS
 * dispatcher needs the raw convention to forge regs[0]. Used for the
 * seccomp filter install (bypasses the fake seccomp()/prctl() PLT hooks)
 * and for every syscall executed inside the SIGSYS handler. */
long vfs_raw_syscall6(long nr, long a0, long a1, long a2, long a3, long a4, long a5);

/* SIGSYS dispatcher core (async-signal-safe: stack buffers +
 * vfs_raw_syscall6 only — no malloc/stdio/snprintf). Reads nr/args from
 * uc_mcontext, translates/forges, writes regs[0]. NO pc adjustment: the
 * kernel 6.6.118 signal frame already saves PC = SVC+4 (device-measured,
 * TASK-058) — sigreturn resumes past the trapped SVC by itself. */
void vfs_seccomp_dispatch(siginfo_t *info, ucontext_t *uc);

/* Proc mount table helpers */
int is_proc_mount_table(const char *path);
int serve_proc_mount_table(const char *path);

/* DRI helpers */
extern uint64_t g_dri_fd_mask[MAX_TRACKED_FDS / 64];
bool is_dri_fd(int fd);
void set_dri_fd(int fd);
void clear_dri_fd(int fd);
bool is_dri_path(const char *path);
bool is_dri_stat_target(const char *path);
int emulate_dri_ioctl(int fd, unsigned long request, unsigned long arg);

/* TASK-049: KGSL / dma-heap device fd tracking + audit tracer.
 * g_dev_fd_mask tracks fds opened on /dev/kgsl-3d and /dev/dma_heap paths.
 * alw_dev_ioctl_trace() logs ioctl traffic on those fds (and DRI fds) when
 * ALW_KGSL_TRACE=1, for the zero-copy allocation-path audit. */
extern uint64_t g_dev_fd_mask[MAX_TRACKED_FDS / 64];
bool is_dev_fd(int fd);
void set_dev_fd(int fd);
void clear_dev_fd(int fd);
bool is_kgsl_path(const char *path);
bool is_dma_heap_path(const char *path);
bool is_dev_open_trackable(const char *path);
bool alw_dev_trace_enabled(void);
void alw_dev_fd_info(int fd, char *out, size_t outsz);
void alw_dev_ioctl_trace(int fd, unsigned long request, void *arg);
void alw_dev_open_trace(const char *path, int fd);
void alw_dev_trace_raw(const char *buf, int n);

/* PTY helpers */
int alw_ioctl_swallow(unsigned long request);
pid_t alw_pgrp_for_fd(int fd);
void alw_pgrp_set_locked(int fd, pid_t pgrp);
