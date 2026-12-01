#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/openat2.h>
#include <mntent.h>
#include <pthread.h>
#include <pwd.h>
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

/* ============================================================================
 * Configuration & In-Memory Prefix Mount Table
 * ============================================================================ */

#define MAX_MOUNTS 32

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

static char g_profile_root[PATH_MAX] = "";
static char g_fakefs_root[PATH_MAX] = "";
static char g_runtime_dir[PATH_MAX] = "";
static char g_ld_path[PATH_MAX] = "";
static char g_libpath[PATH_MAX * 4] = "";
static char g_proot_path[PATH_MAX] = "";
static char g_preload_path[PATH_MAX] = "";
static char g_self_exe_virtual[PATH_MAX] = "";

static size_t g_profile_root_len = 0;
static mount_entry_t g_mounts[MAX_MOUNTS];
static size_t g_num_mounts = 0;
static bool g_initialized = false;
static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread bool g_in_init = false;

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

/* Original libc function pointers */
static long (*real_syscall)(long, ...) = NULL;
static int (*real_open)(const char *, int, ...) = NULL;
static int (*real_open64)(const char *, int, ...) = NULL;
static int (*real_openat)(int, const char *, int, ...) = NULL;
static int (*real_openat64)(int, const char *, int, ...) = NULL;
static FILE *(*real_fopen)(const char *, const char *) = NULL;
static FILE *(*real_fopen64)(const char *, const char *) = NULL;
static FILE *(*real_freopen)(const char *, const char *, FILE *) = NULL;
static FILE *(*real_freopen64)(const char *, const char *, FILE *) = NULL;
static FILE *(*real_setmntent)(const char *, const char *) = NULL;
static FILE *(*real_fdopen)(int, const char *) = NULL;
static DIR *(*real_opendir)(const char *) = NULL;
static DIR *(*real_fdopendir)(int) = NULL;
static struct dirent *(*real_readdir)(DIR *) = NULL;
static struct dirent64 *(*real_readdir64)(DIR *) = NULL;
static int (*real_scandir)(const char *, struct dirent ***,
                           int (*)(const struct dirent *),
                           int (*)(const struct dirent **, const struct dirent **)) = NULL;
static int (*real_scandir64)(const char *, struct dirent64 ***,
                             int (*)(const struct dirent64 *),
                             int (*)(const struct dirent64 **, const struct dirent64 **)) = NULL;
static void *(*real_dlopen)(const char *, int) = NULL;
static char *(*real_realpath)(const char *, char *) = NULL;
static char *(*real_canonicalize_file_name)(const char *) = NULL;
static int (*real_newfstatat)(int, const char *, struct stat *, int) = NULL;
static int (*real_fstatat)(int, const char *, struct stat *, int) = NULL;
static int (*real_fstatat64)(int, const char *, struct stat64 *, int) = NULL;
static int (*real_statx)(int, const char *, int, unsigned int, struct statx *) = NULL;
static int (*real_faccessat)(int, const char *, int, int) = NULL;
static int (*real_faccessat2)(int, const char *, int, int) = NULL;
static int (*real_access)(const char *, int) = NULL;
static ssize_t (*real_readlink)(const char *, char *, size_t) = NULL;
static ssize_t (*real_readlinkat)(int, const char *, char *, size_t) = NULL;
static char *(*real_getcwd)(char *, size_t) = NULL;
static int (*real_chdir)(const char *) = NULL;
static int (*real_mkdirat)(int, const char *, mode_t) = NULL;
static int (*real_mkdir)(const char *, mode_t) = NULL;
static int (*real_unlinkat)(int, const char *, int) = NULL;
static int (*real_unlink)(const char *) = NULL;
static int (*real_rmdir)(const char *) = NULL;
static int (*real_renameat)(int, const char *, int, const char *) = NULL;
static int (*real_renameat2)(int, const char *, int, const char *, unsigned int) = NULL;
static int (*real_rename)(const char *, const char *) = NULL;
static int (*real_mkstemp)(char *) = NULL;
static int (*real_mkstemp64)(char *) = NULL;
static int (*real_mkstemps)(char *, int) = NULL;
static int (*real_mkstemps64)(char *, int) = NULL;
static int (*real_mkostemp)(char *, int) = NULL;
static int (*real_mkostemp64)(char *, int) = NULL;
static char *(*real_mkdtemp)(char *) = NULL;
static int (*real_bind)(int, const struct sockaddr *, socklen_t) = NULL;
static int (*real_connect)(int, const struct sockaddr *, socklen_t) = NULL;
static ssize_t (*real_sendto)(int, const void *, size_t, int, const struct sockaddr *, socklen_t) = NULL;
static int (*real_socket)(int, int, int) = NULL;
static ssize_t (*real_recvfrom)(int, void *, size_t, int, const struct sockaddr *,
                                socklen_t *) = NULL;
static int (*real_getaddrinfo)(const char *, const char *, const struct addrinfo *,
                               struct addrinfo **) = NULL;
static void (*real_freeaddrinfo)(struct addrinfo *) = NULL;
static int (*real_gethostbyname_r)(const char *, struct hostent *, char *, size_t,
                                   struct hostent **, int *) = NULL;
static int (*real_gethostbyname2_r)(const char *, int, struct hostent *, char *, size_t,
                                    struct hostent **, int *) = NULL;
static struct hostent *(*real_gethostbyname)(const char *) = NULL;
static struct hostent *(*real_gethostbyname2)(const char *, int) = NULL;
static int (*real_prctl)(int, ...) = NULL;
static int (*real_sigaction)(int, const struct sigaction *, struct sigaction *) = NULL;
static int (*real_getpwuid_r)(uid_t, struct passwd *, char *, size_t, struct passwd **) = NULL;
static int (*real_fstat)(int, struct stat *) = NULL;
static int (*real_fstat64)(int, struct stat64 *) = NULL;
static int (*real_statvfs)(const char *, struct statvfs *) = NULL;
static int (*real_statvfs64)(const char *, struct statvfs *) = NULL;
static int (*real_statfs)(const char *, struct statfs *) = NULL;
static int (*real_statfs64)(const char *, struct statfs *) = NULL;
static int (*real_ioctl)(int, unsigned long, ...) = NULL;
static void *(*real_mmap)(void *, size_t, int, int, int, off_t) = NULL;
static void *(*real_mmap64)(void *, size_t, int, int, int, off64_t) = NULL;
static int (*real_close)(int) = NULL;
static int (*real_dup)(int) = NULL;
static int (*real_dup2)(int, int) = NULL;
static int (*real_dup3)(int, int, int) = NULL;
static int (*real_fcntl)(int, int, ...) = NULL;
static int (*real_fcntl64)(int, int, ...) = NULL;
static int (*real_execve)(const char *, char *const[], char *const[]) = NULL;
static int (*real_posix_spawn)(pid_t *, const char *,
                               const posix_spawn_file_actions_t *,
                               const posix_spawnattr_t *,
                               char *const[], char *const[]) = NULL;
static int (*real_posix_spawnp)(pid_t *, const char *,
                                const posix_spawn_file_actions_t *,
                                const posix_spawnattr_t *,
                                char *const[], char *const[]) = NULL;

static void strip_trailing_slash(char *s) {
    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/') {
        s[--len] = '\0';
    }
}

static void add_mount(const char *guest_prefix, const char *host_prefix, mount_kind_t kind) {
    if (g_num_mounts >= MAX_MOUNTS || !guest_prefix || !guest_prefix[0]) return;
    mount_entry_t *m = &g_mounts[g_num_mounts++];
    snprintf(m->guest_prefix, sizeof(m->guest_prefix), "%s", guest_prefix);
    strip_trailing_slash(m->guest_prefix);
    m->guest_len = strlen(m->guest_prefix);
    m->kind = kind;
    if (host_prefix && host_prefix[0]) {
        snprintf(m->host_prefix, sizeof(m->host_prefix), "%s", host_prefix);
        strip_trailing_slash(m->host_prefix);
        m->host_len = strlen(m->host_prefix);
    } else {
        m->host_prefix[0] = '\0';
        m->host_len = 0;
    }
}

static int cmp_mount_desc(const void *a, const void *b) {
    const mount_entry_t *ma = (const mount_entry_t *)a;
    const mount_entry_t *mb = (const mount_entry_t *)b;
    if (mb->guest_len > ma->guest_len) return 1;
    if (mb->guest_len < ma->guest_len) return -1;
    return 0;
}

static void resolve_syms(void) {
    if (real_syscall) return;
    bool prev_in_init = g_in_init;
    g_in_init = true;
    real_syscall = dlsym(RTLD_NEXT, "syscall");
    real_open = dlsym(RTLD_NEXT, "open");
    real_openat = dlsym(RTLD_NEXT, "openat");
    real_fopen = dlsym(RTLD_NEXT, "fopen");
    real_freopen = dlsym(RTLD_NEXT, "freopen");
    real_setmntent = dlsym(RTLD_NEXT, "setmntent");
    real_fdopen = dlsym(RTLD_NEXT, "fdopen");
    real_opendir = dlsym(RTLD_NEXT, "opendir");
    real_readdir = dlsym(RTLD_NEXT, "readdir");
    real_scandir = dlsym(RTLD_NEXT, "scandir");
    real_fdopendir = dlsym(RTLD_NEXT, "fdopendir");
    real_dlopen = dlsym(RTLD_NEXT, "dlopen");
    real_realpath = dlsym(RTLD_NEXT, "realpath");
    real_canonicalize_file_name = dlsym(RTLD_NEXT, "canonicalize_file_name");
    real_fstatat = dlsym(RTLD_NEXT, "fstatat");
    real_statx = dlsym(RTLD_NEXT, "statx");
    real_faccessat = dlsym(RTLD_NEXT, "faccessat");
    real_access = dlsym(RTLD_NEXT, "access");
    real_readlink = dlsym(RTLD_NEXT, "readlink");
    real_readlinkat = dlsym(RTLD_NEXT, "readlinkat");
    real_getcwd = dlsym(RTLD_NEXT, "getcwd");
    real_chdir = dlsym(RTLD_NEXT, "chdir");
    real_mkdirat = dlsym(RTLD_NEXT, "mkdirat");
    real_mkdir = dlsym(RTLD_NEXT, "mkdir");
    real_unlinkat = dlsym(RTLD_NEXT, "unlinkat");
    real_unlink = dlsym(RTLD_NEXT, "unlink");
    real_rmdir = dlsym(RTLD_NEXT, "rmdir");
    real_renameat = dlsym(RTLD_NEXT, "renameat");
    real_renameat2 = dlsym(RTLD_NEXT, "renameat2");
    real_rename = dlsym(RTLD_NEXT, "rename");
    real_mkstemp = dlsym(RTLD_NEXT, "mkstemp");
    real_mkstemps = dlsym(RTLD_NEXT, "mkstemps");
    real_mkostemp = dlsym(RTLD_NEXT, "mkostemp");
    real_mkdtemp = dlsym(RTLD_NEXT, "mkdtemp");
    real_bind = dlsym(RTLD_NEXT, "bind");
    real_connect = dlsym(RTLD_NEXT, "connect");
    real_sendto = dlsym(RTLD_NEXT, "sendto");
    real_socket = dlsym(RTLD_NEXT, "socket");
    real_recvfrom = dlsym(RTLD_NEXT, "recvfrom");
    real_getaddrinfo = dlsym(RTLD_NEXT, "getaddrinfo");
    real_freeaddrinfo = dlsym(RTLD_NEXT, "freeaddrinfo");
    real_gethostbyname_r = dlsym(RTLD_NEXT, "gethostbyname_r");
    real_gethostbyname2_r = dlsym(RTLD_NEXT, "gethostbyname2_r");
    real_gethostbyname = dlsym(RTLD_NEXT, "gethostbyname");
    real_gethostbyname2 = dlsym(RTLD_NEXT, "gethostbyname2");
    real_prctl = dlsym(RTLD_NEXT, "prctl");
    real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    real_getpwuid_r = dlsym(RTLD_NEXT, "getpwuid_r");
    real_fstat = dlsym(RTLD_NEXT, "fstat");
    real_statvfs = dlsym(RTLD_NEXT, "statvfs");
    real_statvfs64 = dlsym(RTLD_NEXT, "statvfs64");
    real_statfs = dlsym(RTLD_NEXT, "statfs");
    real_statfs64 = dlsym(RTLD_NEXT, "statfs64");
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_mmap = dlsym(RTLD_NEXT, "mmap");
    real_close = dlsym(RTLD_NEXT, "close");
    real_dup = dlsym(RTLD_NEXT, "dup");
    real_dup2 = dlsym(RTLD_NEXT, "dup2");
    real_dup3 = dlsym(RTLD_NEXT, "dup3");
    real_fcntl = dlsym(RTLD_NEXT, "fcntl");
    real_execve = dlsym(RTLD_NEXT, "execve");
    real_posix_spawn = dlsym(RTLD_NEXT, "posix_spawn");
    real_posix_spawnp = dlsym(RTLD_NEXT, "posix_spawnp");
    g_in_init = prev_in_init;
}

static void sigsys_enosys_handler(int sig, siginfo_t *info, void *ctx) {
    (void)sig;
    (void)info;
#ifdef __aarch64__
    if (ctx) {
        ucontext_t *uc = (ucontext_t *)ctx;
        uc->uc_mcontext.regs[0] = (unsigned long long)(-ENOSYS);
    }
#else
    (void)ctx;
#endif
}

static void install_sigsys_handler(void) {
    if (!real_sigaction) {
        real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sigsys_enosys_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    if (real_sigaction) {
        real_sigaction(SIGSYS, &sa, NULL);
    }
}

int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact) {
    if (!real_sigaction) {
        real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    }
    if (!real_sigaction) {
        errno = ENOSYS;
        return -1;
    }
    if (signum == SIGSYS && act && act->sa_handler != SIG_IGN) {
        /* Preserve our seccomp SIGSYS -> -ENOSYS trap; bash -i otherwise
         * installs its terminating_signals_handler and dies with 159. */
        return real_sigaction(SIGSYS, NULL, oldact);
    }
    return real_sigaction(signum, act, oldact);
}

__attribute__((constructor))
static void vfs_preload_init(void) {
    if (g_initialized || g_in_init) return;
    pthread_mutex_lock(&g_init_lock);
    if (g_initialized) {
        pthread_mutex_unlock(&g_init_lock);
        return;
    }
    g_in_init = true;
    install_sigsys_handler();

    const char *root = getenv("ALW_LD_FAST_ROOT");
    if (root && root[0]) {
        snprintf(g_profile_root, sizeof(g_profile_root), "%s", root);
        strip_trailing_slash(g_profile_root);
        g_profile_root_len = strlen(g_profile_root);
    }

    const char *fakefs = getenv("ALW_LD_FAST_FAKEFS");
    if (fakefs && fakefs[0]) {
        snprintf(g_fakefs_root, sizeof(g_fakefs_root), "%s", fakefs);
        strip_trailing_slash(g_fakefs_root);
    }

    const char *rt = getenv("ALW_LD_FAST_RUNTIME");
    if (rt && rt[0]) {
        snprintf(g_runtime_dir, sizeof(g_runtime_dir), "%s", rt);
        strip_trailing_slash(g_runtime_dir);
    } else if (g_fakefs_root[0]) {
        snprintf(g_runtime_dir, sizeof(g_runtime_dir), "%s/tmp/rt", g_fakefs_root);
    }

    const char *ld = getenv("ALW_LD_FAST_LD");
    if (ld && ld[0]) {
        snprintf(g_ld_path, sizeof(g_ld_path), "%s", ld);
    }

    const char *libpath = getenv("ALW_LD_FAST_LIBPATH");
    if (libpath && libpath[0]) {
        snprintf(g_libpath, sizeof(g_libpath), "%s", libpath);
    }

    const char *proot = getenv("ALW_PROOT_BIN");
    if (!proot || !proot[0]) proot = getenv("ALW_LD_FAST_PROOT");
    if (proot && proot[0]) {
        snprintf(g_proot_path, sizeof(g_proot_path), "%s", proot);
    }

    const char *preload = getenv("LD_PRELOAD");
    if (preload && preload[0]) {
        snprintf(g_preload_path, sizeof(g_preload_path), "%s", preload);
    }

    const char *v_exe = getenv("ALW_LD_FAST_EXE");
    if (v_exe && v_exe[0]) {
        snprintf(g_self_exe_virtual, sizeof(g_self_exe_virtual), "%s", v_exe);
    }

    if (g_profile_root_len > 0) {
        char tmp_buf[PATH_MAX];

        /* Wayland / PulseAudio runtime socket dir (matches FakeFsManager / ProotRunner) */
        if (g_runtime_dir[0]) {
            add_mount("/tmp/rt", g_runtime_dir, MOUNT_REWRITE);
            add_mount("/run/user/1000", g_runtime_dir, MOUNT_REWRITE);
        }

        /* FakeFsManager-aligned overlays */
        if (g_fakefs_root[0]) {
            char mk_shm[PATH_MAX];
            snprintf(mk_shm, sizeof(mk_shm), "%s/dev", g_fakefs_root);
            raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)mk_shm, 0755, 0, 0, 0);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/dev/shm", g_fakefs_root);
            raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)tmp_buf, 0777, 0, 0, 0);
            raw_syscall6(SYS_fchmodat, AT_FDCWD, (long)tmp_buf, 01777, 0, 0, 0);
            add_mount("/dev/shm", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/tmp", g_fakefs_root);
            add_mount("/tmp", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/var/tmp", g_fakefs_root);
            add_mount("/var/tmp", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/run", g_fakefs_root);
            add_mount("/run", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/etc/resolv.conf", g_fakefs_root);
            add_mount("/etc/resolv.conf", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/etc/hosts", g_fakefs_root);
            add_mount("/etc/hosts", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/sys/class/power_supply", g_fakefs_root);
            add_mount("/sys/class/power_supply", tmp_buf, MOUNT_REWRITE);
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/sys/class/backlight", g_fakefs_root);
            add_mount("/sys/class/backlight", tmp_buf, MOUNT_REWRITE);

            /* Synthetic /proc nodes ONLY when host /proc node is SELinux-unreadable */
            const char *proc_nodes[] = {"/proc/stat", "/proc/uptime", "/proc/loadavg", "/proc/version"};
            for (size_t i = 0; i < 4; i++) {
                if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)proc_nodes[i], R_OK, 0, 0, 0) != 0) {
                    snprintf(tmp_buf, sizeof(tmp_buf), "%s%s", g_fakefs_root, proc_nodes[i]);
                    add_mount(proc_nodes[i], tmp_buf, MOUNT_REWRITE);
                }
            }

            /* Virtual DRI directory (listable /dev/dri) */
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/dev/dri", g_fakefs_root);
            add_mount("/dev/dri", tmp_buf, MOUNT_REWRITE);

            /* Synthetic /sys/dev/char/226:128 when SELinux denies host uevent */
            if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)"/sys/dev/char/226:128/device/uevent", R_OK, 0, 0, 0) != 0) {
                char sys_dri[PATH_MAX], sys_dev[PATH_MAX], sys_sub[PATH_MAX], fbuf[PATH_MAX];
                snprintf(sys_dri, sizeof(sys_dri), "%s/sys/dev/char/226:128", g_fakefs_root);
                snprintf(sys_dev, sizeof(sys_dev), "%s/device", sys_dri);
                snprintf(sys_sub, sizeof(sys_sub), "%s/subsystem", sys_dev);
                /* Ensure directories exist */
                char mk[PATH_MAX];
                snprintf(mk, sizeof(mk), "%s/sys", g_fakefs_root); raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)mk, 0755, 0, 0, 0);
                snprintf(mk, sizeof(mk), "%s/sys/dev", g_fakefs_root); raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)mk, 0755, 0, 0, 0);
                snprintf(mk, sizeof(mk), "%s/sys/dev/char", g_fakefs_root); raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)mk, 0755, 0, 0, 0);
                raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)sys_dri, 0755, 0, 0, 0);
                raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)sys_dev, 0755, 0, 0, 0);
                snprintf(fbuf, sizeof(fbuf), "%s/uevent", sys_dri);
                if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)fbuf, F_OK, 0, 0, 0) != 0) {
                    int ufd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)fbuf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644, 0, 0);
                    if (ufd >= 0) {
                        const char *u = "MAJOR=226\nMINOR=128\nDEVNAME=dri/renderD128\nDEVTYPE=drm_minor\n";
                        write(ufd, u, strlen(u));
                        raw_syscall6(SYS_close, ufd, 0, 0, 0, 0, 0);
                    }
                }
                snprintf(fbuf, sizeof(fbuf), "%s/uevent", sys_dev);
                if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)fbuf, F_OK, 0, 0, 0) != 0) {
                    int ufd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)fbuf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644, 0, 0);
                    if (ufd >= 0) {
                        const char *u = "OF_NAME=qcom,mdss_mdp\nOF_FULLNAME=/soc/qcom,mdss_mdp@ae00000\n";
                        write(ufd, u, strlen(u));
                        raw_syscall6(SYS_close, ufd, 0, 0, 0, 0, 0);
                    }
                }
                if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)sys_sub, F_OK, 0, 0, 0) != 0) {
                    symlink("../../../../bus/platform", sys_sub);
                }
                add_mount("/sys/dev/char/226:128", sys_dri, MOUNT_REWRITE);
            }
        } else {
            snprintf(tmp_buf, sizeof(tmp_buf), "%s/tmp/shm", g_profile_root);
            add_mount("/dev/shm", tmp_buf, MOUNT_REWRITE);
        }

        /* Virtual /dev/dri/renderD128 -> Android DMA-BUF heap */
        if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)"/dev/dma_heap/system", F_OK, 0, 0, 0) == 0) {
            add_mount("/dev/dri/renderD128", "/dev/dma_heap/system", MOUNT_REWRITE);
        } else if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)"/dev/dma_heap/qcom,system", F_OK, 0, 0, 0) == 0) {
            add_mount("/dev/dri/renderD128", "/dev/dma_heap/qcom,system", MOUNT_REWRITE);
        }

        /* Pass-through Android kernel/hardware & app paths */
        add_mount("/dev/kgsl-3d0", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/dma_heap", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/null", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/zero", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/urandom", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/random", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/tty", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/ptmx", NULL, MOUNT_PASSTHROUGH);
        add_mount("/dev/pts", NULL, MOUNT_PASSTHROUGH);
        add_mount("/proc", NULL, MOUNT_PASSTHROUGH);
        add_mount("/sys", NULL, MOUNT_PASSTHROUGH);
        add_mount("/sdcard", NULL, MOUNT_PASSTHROUGH);
        add_mount("/storage", NULL, MOUNT_PASSTHROUGH);
        add_mount("/data", NULL, MOUNT_PASSTHROUGH);
        add_mount("/system", NULL, MOUNT_PASSTHROUGH);
        add_mount("/vendor", NULL, MOUNT_PASSTHROUGH);
        add_mount("/apex", NULL, MOUNT_PASSTHROUGH);

        /* Sort longest prefix first for deterministic O(1) match */
        qsort(g_mounts, g_num_mounts, sizeof(mount_entry_t), cmp_mount_desc);
    }

    g_initialized = true;
    g_in_init = false;
    pthread_mutex_unlock(&g_init_lock);
}

/* ============================================================================
 * Fast Path Translation
 * ============================================================================ */

static inline bool prefix_match(const char *path, const char *prefix, size_t plen) {
    if (strncmp(path, prefix, plen) != 0) return false;
    return path[plen] == '\0' || path[plen] == '/';
}

static const char *translate_path(const char *path, char *buf, size_t bufsz) {
    if (!g_initialized) vfs_preload_init();
    if (!path || path[0] != '/' || g_profile_root_len == 0) {
        return path;
    }

    if (prefix_match(path, g_profile_root, g_profile_root_len)) {
        return path;
    }
    if (g_fakefs_root[0] && prefix_match(path, g_fakefs_root, strlen(g_fakefs_root))) {
        return path;
    }

    for (size_t i = 0; i < g_num_mounts; i++) {
        const mount_entry_t *m = &g_mounts[i];
        if (prefix_match(path, m->guest_prefix, m->guest_len)) {
            if (m->kind == MOUNT_PASSTHROUGH) {
                return path;
            }
            const char *rest = path + m->guest_len;
            int n = snprintf(buf, bufsz, "%s%s", m->host_prefix, rest);
            if (n < 0 || (size_t)n >= bufsz) return path;
            return buf;
        }
    }

    if (strcmp(path, "/") == 0) {
        snprintf(buf, bufsz, "%s", g_profile_root);
    } else {
        int n = snprintf(buf, bufsz, "%s%s", g_profile_root, path);
        if (n < 0 || (size_t)n >= bufsz) return path;
    }
    return buf;
}

static void resolve_host_symlink(const char *host_path, char *out, size_t outsz) {
    char cur[PATH_MAX];
    snprintf(cur, sizeof(cur), "%s", host_path);
    for (int hop = 0; hop < 16; hop++) {
        char link_target[PATH_MAX];
        ssize_t n = (ssize_t)raw_syscall6(SYS_readlinkat, AT_FDCWD, (long)cur, (long)link_target, sizeof(link_target) - 1, 0, 0);
        if (n <= 0) break;
        link_target[n] = '\0';
        if (link_target[0] == '/') {
            char tbuf[PATH_MAX];
            const char *translated = translate_path(link_target, tbuf, sizeof(tbuf));
            snprintf(cur, sizeof(cur), "%s", translated);
        } else {
            const char *slash = strrchr(cur, '/');
            if (!slash) break;
            size_t dlen = (size_t)(slash - cur);
            char next[PATH_MAX];
            if (dlen + 1 + (size_t)n >= sizeof(next)) break;
            memcpy(next, cur, dlen);
            next[dlen] = '/';
            memcpy(next + dlen + 1, link_target, (size_t)n + 1);
            snprintf(cur, sizeof(cur), "%s", next);
        }
    }
    snprintf(out, outsz, "%s", cur);
}

static const char *translate_path_follow(const char *path, char *buf, size_t bufsz) {
    char raw_buf[PATH_MAX];
    const char *raw = translate_path(path, raw_buf, sizeof(raw_buf));
    if (!raw || raw[0] != '/' || g_profile_root_len == 0) {
        return raw;
    }
    bool in_vfs = prefix_match(raw, g_profile_root, g_profile_root_len) ||
                  (g_fakefs_root[0] && prefix_match(raw, g_fakefs_root, strlen(g_fakefs_root)));
    if (!in_vfs) {
        return raw;
    }
    resolve_host_symlink(raw, buf, bufsz);
    return buf;
}

static void reverse_translate_path(const char *host_path, char *out, size_t outsz) {
    if (!g_initialized) vfs_preload_init();
    if (g_profile_root_len > 0 && prefix_match(host_path, g_profile_root, g_profile_root_len)) {
        const char *rest = host_path + g_profile_root_len;
        snprintf(out, outsz, "%s", rest[0] ? rest : "/");
        return;
    }
    if (g_fakefs_root[0]) {
        size_t flen = strlen(g_fakefs_root);
        if (prefix_match(host_path, g_fakefs_root, flen)) {
            const char *rest = host_path + flen;
            snprintf(out, outsz, "%s", rest[0] ? rest : "/");
            return;
        }
    }
    snprintf(out, outsz, "%s", host_path);
}

static bool is_proc_self_exe(const char *path) {
    if (!path) return false;
    if (strcmp(path, "/proc/self/exe") == 0) return true;
    char pid_exe[64];
    snprintf(pid_exe, sizeof(pid_exe), "/proc/%d/exe", (int)getpid());
    return strcmp(path, pid_exe) == 0;
}

static ssize_t handle_proc_self_exe(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
    if (g_self_exe_virtual[0]) {
        size_t len = strlen(g_self_exe_virtual);
        size_t copy = len < bufsiz ? len : bufsiz;
        memcpy(buf, g_self_exe_virtual, copy);
        return (ssize_t)copy;
    }
    char raw[PATH_MAX];
    ssize_t n = real_readlinkat
                    ? real_readlinkat(dirfd, pathname, raw, sizeof(raw) - 1)
                    : (ssize_t)real_syscall(SYS_readlinkat, dirfd, pathname, raw, sizeof(raw) - 1);
    if (n > 0) {
        raw[n] = '\0';
        char vpath[PATH_MAX];
        reverse_translate_path(raw, vpath, sizeof(vpath));
        size_t vlen = strlen(vpath);
        size_t copy = vlen < bufsiz ? vlen : bufsiz;
        memcpy(buf, vpath, copy);
        return (ssize_t)copy;
    }
    return n;
}

/* ============================================================================
 * Virtual /dev/dri/renderD128 Tracking & DRM Emulation (Lock-Free Hot Path)
 * ============================================================================ */

#define DRI_GUEST_PATH "/dev/dri/renderD128"
#define DRI_DEV_MAJOR  226
#define DRI_DEV_MINOR  128
#define MAX_TRACKED_FDS 1024
#define MAX_DRI_BOS     256

static uint64_t g_dri_fd_mask[MAX_TRACKED_FDS / 64];

static inline bool is_dri_fd(int fd) {
    if (__builtin_expect(fd < 0 || fd >= MAX_TRACKED_FDS, 0)) return false;
    uint64_t word = __atomic_load_n(&g_dri_fd_mask[fd >> 6], __ATOMIC_RELAXED);
    return ((word >> (fd & 63)) & 1ULL) != 0;
}

static inline void set_dri_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_or(&g_dri_fd_mask[fd >> 6], 1ULL << (fd & 63), __ATOMIC_RELEASE);
    }
}

static inline void clear_dri_fd(int fd) {
    if (fd >= 0 && fd < MAX_TRACKED_FDS) {
        __atomic_fetch_and(&g_dri_fd_mask[fd >> 6], ~(1ULL << (fd & 63)), __ATOMIC_RELEASE);
    }
}

static inline bool is_dri_path(const char *path) {
    return path != NULL && strcmp(path, DRI_GUEST_PATH) == 0;
}

static inline bool is_dri_stat_target(const char *path) {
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

static int is_proc_mount_table(const char *path) {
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
static int serve_proc_mount_table(const char *path) {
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
    return fd;
}

int openat2(int dirfd, const char *pathname, const struct open_how *how, size_t size) {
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
    return fd;
}

int close(int fd) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    }
    clear_dri_fd(fd);
    return (int)raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
}

int dup(int oldfd) {
    resolve_syms();
    int newfd = real_dup ? real_dup(oldfd) : (int)real_syscall(SYS_dup, oldfd);
    if (newfd >= 0 && is_dri_fd(oldfd)) set_dri_fd(newfd);
    return newfd;
}

int dup2(int oldfd, int newfd) {
    resolve_syms();
    int rc = real_dup2 ? real_dup2(oldfd, newfd) : (int)real_syscall(SYS_dup3, oldfd, newfd, 0);
    if (rc >= 0) {
        if (is_dri_fd(oldfd)) set_dri_fd(rc);
        else clear_dri_fd(rc);
    }
    return rc;
}

int dup3(int oldfd, int newfd, int flags) {
    resolve_syms();
    int rc = real_dup3 ? real_dup3(oldfd, newfd, flags) : (int)real_syscall(SYS_dup3, oldfd, newfd, flags);
    if (rc >= 0) {
        if (is_dri_fd(oldfd)) set_dri_fd(rc);
        else clear_dri_fd(rc);
    }
    return rc;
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

int statvfs(const char *path, struct statvfs *buf) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        if (real_statvfs) return real_statvfs(path, buf);
        return (int)raw_syscall6(98, (long)path, (long)buf, 0, 0, 0, 0); /* SYS_statvfs */
    }
    char tbuf[PATH_MAX];
    const char *tp = statvfs_translate(path, tbuf, sizeof(tbuf));
    int rc;
    if (real_statvfs) {
        rc = real_statvfs(tp, buf);
    } else {
        rc = (int)raw_syscall6(98, (long)tp, (long)buf, 0, 0, 0, 0); /* SYS_statvfs */
    }
    if (rc == 0 && vfs_root_matches(tp)) {
        buf->f_flag &= ~(unsigned long)ST_RDONLY;
    }
    return rc;
}

int statvfs64(const char *path, struct statvfs64 *buf) {
    return statvfs(path, (struct statvfs *)buf);
}

int statfs(const char *path, struct statfs *buf) {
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

/* ============================================================================
 * Zero-Overhead Hot-Path ioctl() & mmap() with Virtual DRM Emulation
 * ============================================================================ */

static int emulate_dri_ioctl(int fd, unsigned long request, unsigned long arg) {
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


/* ============================================================================
 * PTY / termios Android SELinux compatibility (PRoot -0 parity).
 * Android app domains deny many pty ioctls (TCGETS/TCSETS/TIOCSCTTY/TIOCSPGRP)
 * on app-owned /dev/pts, which makes isatty()->false and tcgetattr()->EACCES.
 * kitty (fast_data_types.spawn) and quickshell rely on these before exec;
 * PRoot intercepts ioctl, ld_fast must too. Hooks are additive + swallow
 * EPERM/EACCES while preserving real behavior when it works.
 * ============================================================================ */
#ifndef TCGETS
#define TCGETS 0x5401
#endif
#ifndef TCSETS
#define TCSETS 0x5402
#endif
#ifndef TCSETSW
#define TCSETSW 0x5403
#endif
#ifndef TCSETSF
#define TCSETSF 0x5404
#endif
#ifndef TCSBRK
#define TCSBRK 0x5409
#endif
#ifndef TCXONC
#define TCXONC 0x540A
#endif
#ifndef TCFLSH
#define TCFLSH 0x540B
#endif
#ifndef TIOCEXCL
#define TIOCEXCL 0x540C
#endif
#ifndef TIOCNXCL
#define TIOCNXCL 0x540D
#endif
#ifndef TIOCSCTTY
#define TIOCSCTTY 0x540E
#endif
#ifndef TIOCGPGRP
#define TIOCGPGRP 0x540F
#endif
#ifndef TIOCSPGRP
#define TIOCSPGRP 0x5410
#endif
#ifndef TIOCSTI
#define TIOCSTI 0x5412
#endif
#ifndef TIOCGWINSZ
#define TIOCGWINSZ 0x5413
#endif
#ifndef TIOCSWINSZ
#define TIOCSWINSZ 0x5414
#endif
#ifndef TIOCNOTTY
#define TIOCNOTTY 0x5422
#endif
#ifndef TIOCGPTN
#define TIOCGPTN 0x80045430
#endif
#ifndef TIOCSPTLCK
#define TIOCSPTLCK 0x40045431
#endif

static int alw_ioctl_swallow(unsigned long request) {
    switch (request) {
        case TCSBRK:
        case TCXONC:
        case TCFLSH:
        case TIOCEXCL:
        case TIOCNXCL:
        case TIOCSCTTY:
        case TIOCNOTTY:
        case TIOCSPGRP:
        case TIOCSTI:
        case TIOCSPTLCK:
        case TCSETS:
        case TCSETSW:
        case TCSETSF:
            return 1;
        default:
            return 0;
    }
}

static void alw_sane_termios(struct termios *t) {
    if (!t) return;
    memset(t, 0, sizeof(*t));
    t->c_iflag = ICRNL | IXON;
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = B38400 | CS8 | CREAD;
    t->c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
    t->c_cc[VINTR] = 3;   /* ^C */
    t->c_cc[VQUIT] = 28;  /* ^\ */
    t->c_cc[VERASE] = 127;
    t->c_cc[VKILL] = 21;  /* ^U */
    t->c_cc[VEOF] = 4;    /* ^D */
    t->c_cc[VSTART] = 17; /* ^Q */
    t->c_cc[VSTOP] = 19;  /* ^S */
    t->c_cc[VSUSP] = 26;  /* ^Z */
    t->c_ispeed = B38400;
    t->c_ospeed = B38400;
}

int tcgetattr(int fd, struct termios *termios_p) {
    resolve_syms();
    if (!termios_p) { errno = EINVAL; return -1; }
    int rc = real_ioctl ? real_ioctl(fd, TCGETS, termios_p)
                        : (int)real_syscall(SYS_ioctl, fd, TCGETS, (unsigned long)termios_p);
    if (rc == 0) return 0;
    /* Android denies TCGETS on app pts; supply sane defaults instead of EACCES. */
    alw_sane_termios(termios_p);
    errno = 0;
    return 0;
}

int tcsetattr(int fd, int optional_actions, const struct termios *termios_p) {
    resolve_syms();
    if (!termios_p) { errno = EINVAL; return -1; }
    unsigned long req = TCSETS;
    if (optional_actions == TCSADRAIN) req = TCSETSW;
    else if (optional_actions == TCSAFLUSH) req = TCSETSF;
    int rc = real_ioctl ? real_ioctl(fd, req, (unsigned long)(uintptr_t)termios_p)
                        : (int)real_syscall(SYS_ioctl, fd, req, (unsigned long)(uintptr_t)termios_p);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM || errno == ENOTTY || errno == EINVAL) { errno = 0; return 0; }
    return rc;
}

int tcflush(int fd, int queue_selector) {
    resolve_syms();
    int rc = real_ioctl ? real_ioctl(fd, TCFLSH, (unsigned long)queue_selector)
                        : (int)real_syscall(SYS_ioctl, fd, TCFLSH, (unsigned long)queue_selector);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM || errno == ENOTTY || errno == EINVAL) { errno = 0; return 0; }
    return rc;
}

int tcdrain(int fd) {
    resolve_syms();
    int rc = real_ioctl ? real_ioctl(fd, TCSBRK, 1UL) : (int)real_syscall(SYS_ioctl, fd, TCSBRK, 1UL);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM || errno == ENOTTY) { errno = 0; return 0; }
    return rc;
}

int tcflow(int fd, int action) {
    resolve_syms();
    int rc = real_ioctl ? real_ioctl(fd, TCXONC, (unsigned long)action)
                        : (int)real_syscall(SYS_ioctl, fd, TCXONC, (unsigned long)action);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM || errno == ENOTTY) { errno = 0; return 0; }
    return rc;
}

int tcsendbreak(int fd, int duration) {
    (void)duration;
    resolve_syms();
    int rc = real_ioctl ? real_ioctl(fd, TCSBRK, 0UL) : (int)real_syscall(SYS_ioctl, fd, TCSBRK, 0UL);
    if (rc == 0) return 0;
    if (errno == EACCES || errno == EPERM || errno == ENOTTY) { errno = 0; return 0; }
    return rc;
}

/* ============================================================================
 * Foreground process group table (POSIX job control parity, PRoot -0).
 *
 * Android app domains deny TIOCGPGRP/TIOCSPGRP on app-owned /dev/pts, so
 * tcgetpgrp() fails with ENOTTY and bash -i cannot confirm it is the
 * foreground process group. It then stops itself with SIGTTIN (the
 * "no job control" symptom). Keep a small per-fd foreground pgrp table:
 * tcsetpgrp stores, tcgetpgrp reads. When the table has no entry for an fd,
 * fall back to the calling process's own pgrp (a terminal this process owns
 * treats *itself* as foreground — this is what stops the SIGTTIN self-stop).
 * No allocation in the hot path; fixed array, linear scan, same locking
 * pattern as the mount table.
 * ==========================================================================*/
#define ALW_MAX_PGRP_FDS 64

typedef struct {
    int fd;
    pid_t pgrp;
} pgrp_entry_t;

static pgrp_entry_t g_pgrp_table[ALW_MAX_PGRP_FDS];
static size_t g_num_pgrp_fds = 0;
static pthread_mutex_t g_pgrp_lock = PTHREAD_MUTEX_INITIALIZER;

static pid_t alw_pgrp_get_locked(int fd) {
    for (size_t i = 0; i < g_num_pgrp_fds; i++) {
        if (g_pgrp_table[i].fd == fd) return g_pgrp_table[i].pgrp;
    }
    return (pid_t)-1;
}

static void alw_pgrp_set_locked(int fd, pid_t pgrp) {
    for (size_t i = 0; i < g_num_pgrp_fds; i++) {
        if (g_pgrp_table[i].fd == fd) { g_pgrp_table[i].pgrp = pgrp; return; }
    }
    if (g_num_pgrp_fds < ALW_MAX_PGRP_FDS) {
        g_pgrp_table[g_num_pgrp_fds].fd = fd;
        g_pgrp_table[g_num_pgrp_fds].pgrp = pgrp;
        g_num_pgrp_fds++;
    }
}

static pid_t alw_pgrp_for_fd(int fd) {
    resolve_syms();
    pthread_mutex_lock(&g_pgrp_lock);
    pid_t pgrp = alw_pgrp_get_locked(fd);
    pthread_mutex_unlock(&g_pgrp_lock);
    if (pgrp != (pid_t)-1) return pgrp;
    /* No stored entry: issue the raw TIOCGPGRP ioctl; on denial (Android)
     * fall back to the calling process's own pgrp so the process is treated
     * as the foreground of a terminal it owns. */
    pid_t out = (pid_t)-1;
    int rc = (int)raw_syscall6(SYS_ioctl, fd, TIOCGPGRP, (long)&out, 0, 0, 0);
    if (rc == 0 && out != (pid_t)-1) return out;
    long r = real_syscall ? real_syscall(SYS_getpgid, 0) : -1;
    if (r > 0) return (pid_t)r;
    return getpgrp();
}

int tcgetpgrp(int fd) {
    return alw_pgrp_for_fd(fd);
}

int tcsetpgrp(int fd, pid_t pgrp) {
    resolve_syms();
    pthread_mutex_lock(&g_pgrp_lock);
    alw_pgrp_set_locked(fd, pgrp);
    pthread_mutex_unlock(&g_pgrp_lock);
    /* Best-effort raw TIOCSPGRP (may be denied on Android); must not fail. */
    (void)raw_syscall6(SYS_ioctl, fd, TIOCSPGRP, (long)&pgrp, 0, 0, 0);
    errno = 0;
    return 0;
}


/* ttyname_r(3): Android app domains deny reading /dev/pts metadata + ttyname_r;
 * resolve /proc/self/fd/<fd> (own fd) and report /dev/pts/*. kitty `spawn`
 * uses ttyname_r on the slave; a raw EACCES aborts spawn before exec. */
int ttyname_r(int fd, char *buf, size_t buflen) {
    resolve_syms();
    if (!buf || buflen == 0) return EINVAL;
    char proc[64];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
    char link[PATH_MAX];
    ssize_t n = real_readlinkat ? real_readlinkat(AT_FDCWD, proc, link, sizeof(link) - 1)
                                : (ssize_t)real_syscall(SYS_readlinkat, AT_FDCWD, proc, link, sizeof(link) - 1);
    if (n > 0) {
        link[n] = '\0';
        if (strncmp(link, "/dev/pts/", 9) == 0 || strncmp(link, "/dev/tty", 8) == 0 || strcmp(link, "/dev/ptmx") == 0) {
            size_t len = strlen(link);
            if (len + 1 > buflen) return ERANGE;
            memcpy(buf, link, len + 1);
            return 0;
        }
    }
    return ENODEV;
}

char *ttyname(int fd) {
    static char buf[PATH_MAX];
    if (ttyname_r(fd, buf, sizeof(buf)) != 0) return NULL;
    return buf;
}

int __ttyname_r_chk(int fd, char *buf, size_t buflen, size_t nreal) {
    (void)nreal;
    return ttyname_r(fd, buf, buflen);
}

int isatty(int fd) {
    resolve_syms();
    struct termios t;
    if (real_ioctl ? real_ioctl(fd, TCGETS, &t) == 0
                   : (int)real_syscall(SYS_ioctl, fd, TCGETS, (unsigned long)&t) == 0) return 1;
    /* Android denies TCGETS on app-owned pts; classify /dev/pts* + /dev/tty* as tty. */
    char proc[64];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", fd);
    char link[PATH_MAX];
    ssize_t n = real_readlinkat ? real_readlinkat(AT_FDCWD, proc, link, sizeof(link) - 1)
                                : (ssize_t)real_syscall(SYS_readlinkat, AT_FDCWD, proc, link, sizeof(link) - 1);
    if (n > 0) {
        link[n] = '\0';
        if (strncmp(link, "/dev/pts/", 9) == 0) return 1;
        if (strncmp(link, "/dev/tty", 8) == 0) return 1;
        if (strcmp(link, "/dev/ptmx") == 0) return 1;
        if (strcmp(link, "/dev/console") == 0) return 1;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISCHR(st.st_mode)) {
        /* /dev/pts slave reports a char device; glibc isatty would need TCGETS. */
        if (n > 0 && strncmp(link, "/dev/pts/", 9) == 0) return 1;
    }
    return 0;
}

pid_t setsid(void) {
    resolve_syms();
    pid_t r = (pid_t)real_syscall(SYS_setsid);
    if (r == (pid_t)-1 && errno == EPERM) { errno = 0; return (pid_t)real_syscall(SYS_getpid); }
    return r;
}

int grantpt(int fd) {
    (void)fd;
    /* /dev/pts is app-accessible; Android denies chown/chmod on it. PRoot no-op. */
    errno = 0;
    return 0;
}

int unlockpt(int fd) {
    int unlock = 0;
    (void)raw_syscall6(SYS_ioctl, fd, TIOCSPTLCK, (long)&unlock, 0, 0, 0);
    errno = 0;
    return 0;
}

int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    char buf[PATH_MAX];
    const char *tlink = (linkpath && linkpath[0] == '/') ? translate_path(linkpath, buf, sizeof(buf)) : linkpath;
    return (int)raw_syscall6(SYS_symlinkat, (long)target, newdirfd, (long)tlink, 0, 0, 0);
}

int symlink(const char *target, const char *linkpath) {
    return symlinkat(target, AT_FDCWD, linkpath);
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

int drmIsMaster(int fd) {
    (void)fd;
    return 0;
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

int faccessat(int dirfd, const char *pathname, int mode, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_faccessat2, dirfd, (long)pathname, mode, flags, 0, 0);
    }
    resolve_syms();
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return (int)raw_syscall6(SYS_faccessat2, dirfd, (long)tpath, mode, flags, 0, 0);
}

int faccessat2(int dirfd, const char *pathname, int mode, int flags) {
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return (int)raw_syscall6(SYS_faccessat2, dirfd, (long)pathname, mode, flags, 0, 0);
    }
    char buf[PATH_MAX];
    const char *tpath = (pathname && pathname[0] == '/')
                            ? ((flags & AT_SYMLINK_NOFOLLOW)
                                   ? translate_path(pathname, buf, sizeof(buf))
                                   : translate_path_follow(pathname, buf, sizeof(buf)))
                            : pathname;
    return (int)raw_syscall6(SYS_faccessat2, dirfd, (long)tpath, mode, flags, 0, 0);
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
    return (ssize_t)raw_syscall6(SYS_readlinkat, dirfd, (long)tpath, (long)buf, (long)bufsiz, 0, 0);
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
 * Unix Domain Socket Redirection (Wayland / Hyprland / PulseAudio IPC)
 * ============================================================================ */

static int translate_sockaddr_un(const struct sockaddr *addr, socklen_t addrlen,
                                 struct sockaddr_un *out_sun, socklen_t *out_len,
                                 int *out_dirfd) {
    if (out_dirfd) *out_dirfd = -1;
    if (!addr || addr->sa_family != AF_UNIX || addrlen <= sizeof(sa_family_t)) {
        return 0;
    }
    const struct sockaddr_un *sun = (const struct sockaddr_un *)addr;
    if (sun->sun_path[0] == '\0') {
        return 0;
    }
    char orig[sizeof(sun->sun_path) + 1];
    size_t max_path = addrlen - offsetof(struct sockaddr_un, sun_path);
    if (max_path > sizeof(sun->sun_path)) max_path = sizeof(sun->sun_path);
    memcpy(orig, sun->sun_path, max_path);
    orig[max_path] = '\0';

    if (orig[0] != '/') return 0;

    char tbuf[PATH_MAX];
    const char *tpath = translate_path(orig, tbuf, sizeof(tbuf));
    size_t tlen = strlen(tpath);

    if (tlen >= sizeof(out_sun->sun_path)) {
        /* 108-byte sun_path guard (e.g. Hyprland .socket2.sock):
         * open parent dir with O_PATH | O_CLOEXEC and rewrite to /proc/self/fd/<dirfd>/<base> */
        const char *slash = strrchr(tpath, '/');
        if (!slash || slash[1] == '\0') {
            errno = ENAMETOOLONG;
            return -1;
        }
        char parent[PATH_MAX];
        size_t plen = (size_t)(slash - tpath);
        if (plen == 0) {
            parent[0] = '/';
            parent[1] = '\0';
        } else {
            if (plen >= sizeof(parent)) {
                errno = ENAMETOOLONG;
                return -1;
            }
            memcpy(parent, tpath, plen);
            parent[plen] = '\0';
        }
        const char *base = slash + 1;
        int dirfd = real_openat(AT_FDCWD, parent, O_PATH | O_CLOEXEC);
        if (dirfd < 0) {
            return -1;
        }
        char fd_path[sizeof(out_sun->sun_path)];
        int n = snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d/%s", dirfd, base);
        if (n < 0 || (size_t)n >= sizeof(out_sun->sun_path)) {
            close(dirfd);
            errno = ENAMETOOLONG;
            return -1;
        }
        memset(out_sun, 0, sizeof(*out_sun));
        out_sun->sun_family = AF_UNIX;
        memcpy(out_sun->sun_path, fd_path, (size_t)n + 1);
        *out_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n + 1);
        if (out_dirfd) *out_dirfd = dirfd;
        return 1;
    }

    memset(out_sun, 0, sizeof(*out_sun));
    out_sun->sun_family = AF_UNIX;
    memcpy(out_sun->sun_path, tpath, tlen + 1);
    *out_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + tlen + 1);
    return 1;
}

int bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    resolve_syms();
    struct sockaddr_un sun;
    socklen_t newlen = 0;
    int dirfd = -1;
    int rc = translate_sockaddr_un(addr, addrlen, &sun, &newlen, &dirfd);
    if (rc < 0) return -1;
    if (rc > 0) {
        int res = real_bind(sockfd, (const struct sockaddr *)&sun, newlen);
        int saved = errno;
        if (dirfd >= 0) close(dirfd);
        errno = saved;
        return res;
    }
    return real_bind(sockfd, addr, addrlen);
}

/* ============================================================================
 * DNS nameserver redirect (Chromium / any libc resolver under LD_FAST).
 *
 * glibc's stub resolver reads /etc/resolv.conf through *internal*
 * (__open_nocancel-style) calls that no LD_PRELOAD can interpose. On Android
 * there is no host /etc/resolv.conf at all (/etc -> /system/etc), so the
 * resolver silently falls back to its built-in default nameserver 127.0.0.1:53.
 * Nothing listens there, the kernel answers the UDP probe with ICMP
 * port-unreachable, and every getaddrinfo()/res_query() fails with
 * ECONNREFUSED (errno 111) -- which is what broke page loads in Chromium while
 * raw TCP/UDP worked fine.
 *
 * Fix: when a UDP connect/sendto targets a loopback address on port 53, rewrite
 * it to the first real nameserver from the guest's bind-mounted resolv.conf
 * (exposed to us as <fakefs>/etc/resolv.conf). Only loopback destinations are
 * rewritten, so an explicit nameserver keeps working.
 * ============================================================================ */
#define ALW_DNS_NS_MAX 4
static char g_dns_ns[ALW_DNS_NS_MAX][16];
static int g_dns_ns_count = -1; /* -1 = not parsed yet */

static void alw_load_nameservers(void) {
    g_dns_ns_count = 0;
    if (!g_fakefs_root[0]) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/etc/resolv.conf", g_fakefs_root);
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return;
    char buf[1024];
    long n = raw_syscall6(SYS_read, fd, (long)buf, sizeof(buf) - 1, 0, 0, 0);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (n <= 0) return;
    buf[n] = '\0';
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line && g_dns_ns_count < ALW_DNS_NS_MAX;
         line = strtok_r(NULL, "\n", &save)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "nameserver", 10) != 0) continue;
        p += 10;
        while (*p == ' ' || *p == '\t') p++;
        size_t len = 0;
        while (p[len] && p[len] != ' ' && p[len] != '\t' && p[len] != '\r' && len < 15) len++;
        if (len == 0) continue;
        memcpy(g_dns_ns[g_dns_ns_count], p, len);
        g_dns_ns[g_dns_ns_count][len] = '\0';
        g_dns_ns_count++;
    }
}

static int alw_is_loopback_v4(uint32_t be_addr) {
    /* 127.0.0.0/8 in network byte order */
    return (ntohl(be_addr) >> 24) == 127;
}

/* Returns 1 if out was rewritten to a real nameserver. */
static int alw_redirect_dns(const struct sockaddr *addr, socklen_t addrlen,
                            struct sockaddr_storage *out, socklen_t *outlen) {
    if (!addr || addr->sa_family != AF_INET || addrlen < (socklen_t)sizeof(struct sockaddr_in))
        return 0;
    const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
    if (ntohs(sin->sin_port) != 53) return 0;
    if (!alw_is_loopback_v4(sin->sin_addr.s_addr)) return 0;
    if (g_dns_ns_count < 0) alw_load_nameservers();
    if (g_dns_ns_count <= 0) return 0;
    struct sockaddr_in *dst = (struct sockaddr_in *)out;
    memset(dst, 0, sizeof(*dst));
    dst->sin_family = AF_INET;
    dst->sin_port = htons(53);
    if (inet_pton(AF_INET, g_dns_ns[0], &dst->sin_addr) != 1) return 0;
    *outlen = sizeof(*dst);
    return 1;
}

/* Shared DNS-redirect bodies for the public connect()/sendto() entry points, so
 * callers that use the standard socket API get the loopback:53 rewrite. (glibc's
 * own stub resolver bypasses these with inlined syscalls -- that path is handled
 * on the browser side by Chromium's AsyncDns client, which reads resolv.conf via
 * open() and is therefore translated by this preload.) */
static int alw_dns_connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    resolve_syms();
    if (addr && addr->sa_family == AF_INET) {
        struct sockaddr_storage dns;
        socklen_t dnslen = 0;
        if (alw_redirect_dns(addr, addrlen, &dns, &dnslen)) {
            return real_connect(sockfd, (const struct sockaddr *)&dns, dnslen);
        }
    }
    struct sockaddr_un sun;
    socklen_t newlen = 0;
    int dirfd = -1;
    int rc = translate_sockaddr_un(addr, addrlen, &sun, &newlen, &dirfd);
    if (rc < 0) return -1;
    if (rc > 0) {
        int res = real_connect(sockfd, (const struct sockaddr *)&sun, newlen);
        int saved = errno;
        if (dirfd >= 0) close(dirfd);
        errno = saved;
        return res;
    }
    return real_connect(sockfd, addr, addrlen);
}

static ssize_t alw_dns_sendto(int sockfd, const void *buf, size_t len, int flags,
                              const struct sockaddr *dest_addr, socklen_t addrlen) {
    resolve_syms();
    if (dest_addr && dest_addr->sa_family == AF_INET) {
        struct sockaddr_storage dns;
        socklen_t dnslen = 0;
        if (alw_redirect_dns(dest_addr, addrlen, &dns, &dnslen)) {
            return real_sendto ? real_sendto(sockfd, buf, len, flags,
                                             (const struct sockaddr *)&dns, dnslen)
                               : (ssize_t)raw_syscall6(SYS_sendto, sockfd, (long)buf, len,
                                                       flags, (long)&dns, dnslen);
        }
    }
    return real_sendto ? real_sendto(sockfd, buf, len, flags, dest_addr, addrlen)
                       : (ssize_t)raw_syscall6(SYS_sendto, sockfd, (long)buf, len, flags,
                                               (long)dest_addr, addrlen);
}

int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    return alw_dns_connect(sockfd, addr, addrlen);
}

ssize_t sendto(int sockfd, const void *buf, size_t len, int flags,
               const struct sockaddr *dest_addr, socklen_t addrlen) {
    return alw_dns_sendto(sockfd, buf, len, flags, dest_addr, addrlen);
}

/* ============================================================================
 * getaddrinfo()/freeaddrinfo() override.
 *
 * glibc's stub resolver issues __open_nocancel("/etc/resolv.conf") and the
 * internal __connect/__sendto/__sendmmsg entry points, none of which go through
 * the PLT and therefore none of which can be interposed. On Android there is no
 * usable host resolv.conf, so the loopback rewrite in alw_dns_sendto() is never
 * reached for name lookups. We resolve hostnames ourselves with a minimal raw
 * UDP DNS client that reads the guest resolv.conf via alw_load_nameservers(),
 * and only fall back to glibc for the cases glibc already handles (numeric
 * hosts, AI_NUMERICHOST, node == NULL, localhost and /etc/hosts entries).
 *
 * Custom addrinfo nodes are tracked in a registry so freeaddrinfo() can tell
 * our allocations apart from glibc's single-block allocations.
 * ============================================================================ */
#define ALW_AI_MAX_RECORDS 16
#define ALW_AI_CANON_MAX 256

typedef struct alw_ai_alloc {
    struct addrinfo ai;
    struct sockaddr_storage sa;
    char canon[ALW_AI_CANON_MAX];
    struct alw_ai_alloc *reg_next;
} alw_ai_alloc_t;

static pthread_mutex_t g_ai_reg_lock = PTHREAD_MUTEX_INITIALIZER;
static alw_ai_alloc_t *g_ai_reg_head = NULL;

static void alw_ai_register(alw_ai_alloc_t *a) {
    pthread_mutex_lock(&g_ai_reg_lock);
    a->reg_next = g_ai_reg_head;
    g_ai_reg_head = a;
    pthread_mutex_unlock(&g_ai_reg_lock);
}

/* Returns 1 when res is one of our nodes and removes the whole chain from the
 * registry. Returns 0 for glibc-allocated chains. */
static int alw_ai_unregister_chain(struct addrinfo *res) {
    int found = 0;
    pthread_mutex_lock(&g_ai_reg_lock);
    for (alw_ai_alloc_t *p = g_ai_reg_head; p; p = p->reg_next) {
        if (&p->ai == res) {
            found = 1;
            break;
        }
    }
    if (found) {
        for (struct addrinfo *cur = res; cur; cur = cur->ai_next) {
            alw_ai_alloc_t **pp = &g_ai_reg_head;
            while (*pp) {
                if (&(*pp)->ai == cur) {
                    *pp = (*pp)->reg_next;
                    break;
                }
                pp = &(*pp)->reg_next;
            }
        }
    }
    pthread_mutex_unlock(&g_ai_reg_lock);
    return found;
}

static struct addrinfo *alw_ai_new(int family, int socktype, int protocol,
                                   uint16_t port, const void *addrbin,
                                   const char *canon) {
    alw_ai_alloc_t *a = (alw_ai_alloc_t *)calloc(1, sizeof(*a));
    if (!a) return NULL;
    if (family == AF_INET) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&a->sa;
        sin->sin_family = AF_INET;
        sin->sin_port = port;
        memcpy(&sin->sin_addr, addrbin, sizeof(sin->sin_addr));
        a->ai.ai_addrlen = sizeof(*sin);
    } else {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&a->sa;
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = port;
        memcpy(&sin6->sin6_addr, addrbin, sizeof(sin6->sin6_addr));
        a->ai.ai_addrlen = sizeof(*sin6);
    }
    a->ai.ai_family = family;
    a->ai.ai_socktype = socktype;
    a->ai.ai_protocol = protocol;
    a->ai.ai_addr = (struct sockaddr *)&a->sa;
    if (canon && canon[0]) {
        snprintf(a->canon, sizeof(a->canon), "%s", canon);
        a->ai.ai_canonname = a->canon;
    }
    alw_ai_register(a);
    return &a->ai;
}

static unsigned int alw_dns_query_id(void) {
    static unsigned int counter = 0;
    unsigned int v = __sync_add_and_fetch(&counter, 1);
    return (unsigned int)((getpid() * 2654435761u) ^ (v * 40503u)) & 0xffffu;
}

/* Skip a (possibly compressed) DNS name, returning the offset just past it. */
static size_t alw_dns_skip_name(const unsigned char *r, size_t n, size_t off) {
    while (off < n) {
        unsigned char c = r[off];
        if ((c & 0xC0) == 0xC0) {
            if (off + 2 > n) return (size_t)-1;
            return off + 2;
        }
        if (c == 0) return off + 1;
        if ((c & 0xC0) != 0) return (size_t)-1;
        off += 1 + (size_t)c;
    }
    return (size_t)-1;
}

/* Query one nameserver for qtype and append parsed records to the arrays.
 * Returns the number of records appended, or -1 on transport/parse failure. */
static int alw_dns_query_ns(const char *name, uint16_t qtype, const char *ns_ip,
                            struct in_addr *v4, int *nv4,
                            struct in6_addr *v6, int *nv6,
                            int max_records) {
    size_t nlen = strlen(name);
    if (nlen == 0 || nlen >= 253) return -1;

    unsigned char q[512];
    memset(q, 0, sizeof(q));
    uint16_t id = (uint16_t)alw_dns_query_id();
    q[0] = (unsigned char)(id >> 8);
    q[1] = (unsigned char)(id & 0xff);
    q[2] = 0x01; /* RD */
    q[5] = 0x01; /* QDCOUNT = 1 */

    size_t off = 12;
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (l == 0 || l > 63) return -1;
        if (off + 1 + l + 5 > sizeof(q)) return -1;
        q[off++] = (unsigned char)l;
        memcpy(q + off, p, l);
        off += l;
        p = dot ? dot + 1 : p + l;
    }
    q[off++] = 0;
    q[off++] = (unsigned char)(qtype >> 8);
    q[off++] = (unsigned char)(qtype & 0xff);
    q[off++] = 0;
    q[off++] = 1;
    size_t qlen = off;

    int fd = (int)raw_syscall6(SYS_socket, AF_INET, SOCK_DGRAM, 0, 0, 0, 0);
    if (fd < 0) return -1;

    struct timeval tv;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    raw_syscall6(SYS_setsockopt, fd, SOL_SOCKET, SO_RCVTIMEO, (long)&tv,
                 (long)sizeof(tv), 0);

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    if (inet_pton(AF_INET, ns_ip, &dst.sin_addr) != 1) {
        raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
        return -1;
    }

    ssize_t sn = (ssize_t)raw_syscall6(SYS_sendto, fd, (long)q, (long)qlen,
                                       MSG_NOSIGNAL, (long)&dst, (long)sizeof(dst));
    if (sn < 0) {
        raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
        return -1;
    }

    unsigned char r[1500];
    socklen_t rl = sizeof(r);
    ssize_t rn = (ssize_t)raw_syscall6(SYS_recvfrom, fd, (long)r, (long)sizeof(r), 0,
                                       (long)&dst, (long)&rl);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (rn < 12) return -1;
    if (r[0] != (unsigned char)(id >> 8) || r[1] != (unsigned char)(id & 0xff))
        return -1;
    if (!(r[2] & 0x80)) return -1; /* QR bit must be set */
    if ((r[3] & 0x0f) != 0) return -1; /* RCODE */

    size_t n = (size_t)rn;
    uint16_t qd = (uint16_t)((r[4] << 8) | r[5]);
    uint16_t an = (uint16_t)((r[6] << 8) | r[7]);
    size_t pos = 12;
    for (uint16_t i = 0; i < qd; i++) {
        pos = alw_dns_skip_name(r, n, pos);
        if (pos == (size_t)-1 || pos + 4 > n) return -1;
        pos += 4; /* qtype + qclass */
    }

    int added = 0;
    for (uint16_t i = 0; i < an; i++) {
        pos = alw_dns_skip_name(r, n, pos);
        if (pos == (size_t)-1 || pos + 10 > n) break;
        uint16_t type = (uint16_t)((r[pos] << 8) | r[pos + 1]);
        uint16_t cls = (uint16_t)((r[pos + 2] << 8) | r[pos + 3]);
        uint16_t rdlen = (uint16_t)((r[pos + 8] << 8) | r[pos + 9]);
        pos += 10;
        if (pos + rdlen > n) break;
        if (cls == 1) {
            if (type == 1 && rdlen == 4 && qtype == 1 && *nv4 < max_records) {
                memcpy(&v4[*nv4], r + pos, 4);
                (*nv4)++;
                added++;
            } else if (type == 28 && rdlen == 16 && qtype == 28 && *nv6 < max_records) {
                memcpy(&v6[*nv6], r + pos, 16);
                (*nv6)++;
                added++;
            }
        }
        pos += rdlen;
    }
    return added;
}

/* Resolve host through the guest nameservers, then the public fallbacks. */
static void alw_lookup_dns(const char *node, int want_v6,
                           struct in_addr *v4, int *nv4,
                           struct in6_addr *v6, int *nv6) {
    *nv4 = 0;
    *nv6 = 0;
    if (g_dns_ns_count < 0) alw_load_nameservers();

    const char *ns[ALW_DNS_NS_MAX + 2];
    int nsc = 0;
    for (int i = 0; i < g_dns_ns_count && i < ALW_DNS_NS_MAX; i++) {
        ns[nsc++] = g_dns_ns[i];
    }
    if (g_dns_ns_count == 0) {
        ns[nsc++] = "1.1.1.1";
        ns[nsc++] = "8.8.8.8";
    }

    for (int i = 0; i < nsc && *nv4 == 0; i++) {
        alw_dns_query_ns(node, 1, ns[i], v4, nv4, v6, nv6, ALW_AI_MAX_RECORDS);
    }
    if (*nv4 == 0 && g_dns_ns_count > 0) {
        /* Resolv.conf present but every entry failed: try public resolvers. */
        if (alw_dns_query_ns(node, 1, "1.1.1.1", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS) <= 0) {
            alw_dns_query_ns(node, 1, "8.8.8.8", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS);
        }
    }

    if (!want_v6 || *nv6 != 0) return;
    for (int i = 0; i < nsc && *nv6 == 0; i++) {
        alw_dns_query_ns(node, 28, ns[i], v4, nv4, v6, nv6, ALW_AI_MAX_RECORDS);
    }
    if (*nv6 == 0 && g_dns_ns_count > 0) {
        if (alw_dns_query_ns(node, 28, "1.1.1.1", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS) <= 0) {
            alw_dns_query_ns(node, 28, "8.8.8.8", v4, nv4, v6, nv6,
                             ALW_AI_MAX_RECORDS);
        }
    }
}

/* Parse one /etc/hosts file for node and append matching addresses. */
static int alw_parse_hosts_file(const char *path, const char *node,
                                struct in_addr *v4, int *nv4,
                                struct in6_addr *v6, int *nv6,
                                int max_records) {
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)path,
                               O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return 0;
    char buf[4096];
    long n = raw_syscall6(SYS_read, fd, (long)buf, (long)sizeof(buf) - 1, 0, 0, 0);
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
    if (n <= 0) return 0;
    buf[n] = '\0';

    int found = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *toks[32];
        int nt = 0;
        char *sv = NULL;
        for (char *t = strtok_r(line, " \t\r", &sv); t && nt < 32;
             t = strtok_r(NULL, " \t\r", &sv)) {
            toks[nt++] = t;
        }
        if (nt < 2) continue;
        struct in_addr a4;
        struct in6_addr a6;
        int is4 = inet_pton(AF_INET, toks[0], &a4) == 1;
        int is6 = !is4 && inet_pton(AF_INET6, toks[0], &a6) == 1;
        if (!is4 && !is6) continue;
        int match = 0;
        for (int i = 1; i < nt; i++) {
            if (strcasecmp(toks[i], node) == 0) {
                match = 1;
                break;
            }
        }
        if (!match) continue;
        if (is4 && *nv4 < max_records) {
            v4[*nv4] = a4;
            (*nv4)++;
            found++;
        } else if (is6 && *nv6 < max_records) {
            v6[*nv6] = a6;
            (*nv6)++;
            found++;
        }
    }
    return found;
}

static int alw_lookup_hosts(const char *node,
                            struct in_addr *v4, int *nv4,
                            struct in6_addr *v6, int *nv6) {
    *nv4 = 0;
    *nv6 = 0;
    int found = 0;
    char path[PATH_MAX];
    if (g_fakefs_root[0]) {
        snprintf(path, sizeof(path), "%s/etc/hosts", g_fakefs_root);
        found += alw_parse_hosts_file(path, node, v4, nv4, v6, nv6,
                                      ALW_AI_MAX_RECORDS);
    }
    if (g_profile_root[0]) {
        snprintf(path, sizeof(path), "%s/etc/hosts", g_profile_root);
        found += alw_parse_hosts_file(path, node, v4, nv4, v6, nv6,
                                      ALW_AI_MAX_RECORDS);
    }
    return found;
}

static int alw_resolve_service(const char *service, const struct addrinfo *hints,
                               uint16_t *port_out) {
    *port_out = 0;
    if (!service || !service[0]) return 0;
    char *end = NULL;
    long v = strtol(service, &end, 10);
    if (end && *end == '\0') {
        if (v < 0 || v > 65535) return -1;
        *port_out = htons((uint16_t)v);
        return 0;
    }
    int st = hints ? hints->ai_socktype : 0;
    int pr = hints ? hints->ai_protocol : 0;
    const char *proto = NULL;
    if (pr == IPPROTO_TCP || st == SOCK_STREAM) proto = "tcp";
    else if (pr == IPPROTO_UDP || st == SOCK_DGRAM) proto = "udp";
    struct servent *se = getservbyname(service, proto);
    if (!se && proto) se = getservbyname(service, NULL);
    if (!se) return -1;
    *port_out = (uint16_t)se->s_port;
    return 0;
}

static int alw_build_addrinfo(const char *node, uint16_t port,
                              const struct addrinfo *hints,
                              struct in_addr *v4, int nv4,
                              struct in6_addr *v6, int nv6,
                              int want_v4, int want_v6,
                              struct addrinfo **res) {
    int st0 = hints ? hints->ai_socktype : 0;
    int pr0 = hints ? hints->ai_protocol : 0;
    if (st0 == 0 && pr0 == IPPROTO_TCP) st0 = SOCK_STREAM;
    if (st0 == 0 && pr0 == IPPROTO_UDP) st0 = SOCK_DGRAM;

    int socktypes[2];
    int nst = 0;
    if (st0) {
        socktypes[nst++] = st0;
    } else {
        socktypes[nst++] = SOCK_STREAM;
        socktypes[nst++] = SOCK_DGRAM;
    }

    int add_canon = hints && (hints->ai_flags & AI_CANONNAME);
    struct addrinfo *head = NULL;
    struct addrinfo **tail = &head;

    for (int pass = 0; pass < 2; pass++) {
        int count = (pass == 0) ? (want_v4 ? nv4 : 0) : (want_v6 ? nv6 : 0);
        for (int i = 0; i < count; i++) {
            for (int s = 0; s < nst; s++) {
                int st = socktypes[s];
                int proto = pr0;
                if (proto == 0) {
                    if (st == SOCK_STREAM) proto = IPPROTO_TCP;
                    else if (st == SOCK_DGRAM) proto = IPPROTO_UDP;
                }
                const char *canon = (head == NULL && add_canon) ? node : NULL;
                struct addrinfo *ai;
                if (pass == 0) {
                    ai = alw_ai_new(AF_INET, st, proto, port, &v4[i], canon);
                } else {
                    ai = alw_ai_new(AF_INET6, st, proto, port, &v6[i], canon);
                }
                if (!ai) {
                    /* Free whatever we built so far. */
                    struct addrinfo *cur = head;
                    while (cur) {
                        struct addrinfo *next = cur->ai_next;
                        alw_ai_unregister_chain(cur);
                        alw_ai_alloc_t *a =
                            (alw_ai_alloc_t *)((char *)cur - offsetof(alw_ai_alloc_t, ai));
                        free(a);
                        cur = next;
                    }
                    return EAI_MEMORY;
                }
                *tail = ai;
                tail = &ai->ai_next;
            }
        }
    }

    *res = head;
    return head ? 0 : EAI_NONAME;
}

void freeaddrinfo(struct addrinfo *res) {
    if (!res) return;
    resolve_syms();
    if (alw_ai_unregister_chain(res)) {
        struct addrinfo *cur = res;
        while (cur) {
            struct addrinfo *next = cur->ai_next;
            alw_ai_alloc_t *a =
                (alw_ai_alloc_t *)((char *)cur - offsetof(alw_ai_alloc_t, ai));
            free(a);
            cur = next;
        }
        return;
    }
    if (real_freeaddrinfo) real_freeaddrinfo(res);
    else free(res);
}

int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints, struct addrinfo **res) {
    resolve_syms();
    if (res) *res = NULL;
    if (!real_getaddrinfo) return EAI_SYSTEM;

    if (!node) return real_getaddrinfo(node, service, hints, res);
    if (hints && (hints->ai_flags & AI_NUMERICHOST))
        return real_getaddrinfo(node, service, hints, res);

    struct in_addr lit4;
    struct in6_addr lit6;
    if (inet_pton(AF_INET, node, &lit4) == 1 ||
        inet_pton(AF_INET6, node, &lit6) == 1) {
        return real_getaddrinfo(node, service, hints, res);
    }
    /* localhost is served by the Android hosts file, which glibc reads fine. */
    if (strcasecmp(node, "localhost") == 0 ||
        strcasecmp(node, "localhost.localdomain") == 0) {
        return real_getaddrinfo(node, service, hints, res);
    }

    int family = hints ? hints->ai_family : AF_UNSPEC;
    int want_v4 = (family == AF_UNSPEC || family == AF_INET);
    int want_v6 = (family == AF_UNSPEC || family == AF_INET6);
    if (!want_v4 && !want_v6)
        return real_getaddrinfo(node, service, hints, res);

    struct in_addr v4[ALW_AI_MAX_RECORDS];
    struct in6_addr v6[ALW_AI_MAX_RECORDS];
    int nv4 = 0, nv6 = 0;

    if (alw_lookup_hosts(node, v4, &nv4, v6, &nv6) <= 0) {
        alw_lookup_dns(node, want_v6, v4, &nv4, v6, &nv6);
    }

    int have4 = want_v4 && nv4 > 0;
    int have6 = want_v6 && nv6 > 0;
    if (!have4 && !have6)
        return real_getaddrinfo(node, service, hints, res);

    uint16_t port = 0;
    if (alw_resolve_service(service, hints, &port) != 0)
        return real_getaddrinfo(node, service, hints, res);

    int rc = alw_build_addrinfo(node, port, hints, v4, nv4, v6, nv6,
                                want_v4, want_v6, res);
    if (rc == EAI_MEMORY) return rc;
    if (rc != 0) return real_getaddrinfo(node, service, hints, res);
    return 0;
}

/* ============================================================================
 * gethostbyname*() hooks.
 *
 * getent(1) and some legacy callers resolve through gethostbyname2(), which
 * bypasses our getaddrinfo() override. Back it with the same hosts/DNS lookup
 * so those tools see the redirected nameservers too.
 * ============================================================================ */

/* Return 0 on success, -1 when no records exist, -2 when buf is too small. */
static int alw_fill_hostent(const char *name, int af,
                            struct in_addr *v4, int nv4,
                            struct in6_addr *v6, int nv6,
                            struct hostent *ret, char *buf, size_t buflen,
                            struct hostent **result) {
    int naddr = (af == AF_INET6) ? nv6 : nv4;
    if (naddr <= 0) return -1;
    size_t hlen = (af == AF_INET6) ? 16 : 4;
    size_t name_len = strlen(name) + 1;
    size_t al = sizeof(char *);
    size_t indirect = (sizeof(struct in6_addr) > al) ? sizeof(struct in6_addr) : al;
    size_t off = 0;

    if (off + name_len > buflen) return -2;
    char *namep = buf;
    memcpy(namep, name, name_len);
    off = name_len;

    off = (off + al - 1) & ~(al - 1);
    if (off + al > buflen) return -2;
    char **aliases = (char **)(buf + off);
    aliases[0] = NULL;
    off += al;

    size_t list_bytes = (size_t)(naddr + 1) * sizeof(char *);
    if (off + list_bytes > buflen) return -2;
    char **addr_list = (char **)(buf + off);
    off += list_bytes;

    off = (off + indirect - 1) & ~(indirect - 1);
    if (off + hlen * (size_t)naddr > buflen) return -2;
    for (int i = 0; i < naddr; i++) {
        char *dst = buf + off + hlen * (size_t)i;
        if (af == AF_INET6) memcpy(dst, &v6[i], 16);
        else memcpy(dst, &v4[i], 4);
        addr_list[i] = dst;
    }
    addr_list[naddr] = NULL;

    ret->h_name = namep;
    ret->h_aliases = aliases;
    ret->h_addrtype = af;
    ret->h_length = (int)hlen;
    ret->h_addr_list = addr_list;
    if (result) *result = ret;
    return 0;
}

int gethostbyname2_r(const char *name, int af, struct hostent *ret, char *buf,
                     size_t buflen, struct hostent **result, int *h_errnop) {
    resolve_syms();
    if (result) *result = NULL;
    if (!name || !ret || !buf || !result || (af != AF_INET && af != AF_INET6)) {
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }

    struct in_addr lit4;
    struct in6_addr lit6;
    if (af == AF_INET ? inet_pton(AF_INET, name, &lit4) == 1
                      : inet_pton(AF_INET6, name, &lit6) == 1) {
        if (real_gethostbyname2_r)
            return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                         h_errnop);
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }
    if (strcasecmp(name, "localhost") == 0 ||
        strcasecmp(name, "localhost.localdomain") == 0) {
        if (real_gethostbyname2_r)
            return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                         h_errnop);
        if (h_errnop) *h_errnop = HOST_NOT_FOUND;
        return HOST_NOT_FOUND;
    }

    struct in_addr v4[ALW_AI_MAX_RECORDS];
    struct in6_addr v6[ALW_AI_MAX_RECORDS];
    int nv4 = 0, nv6 = 0;
    if (alw_lookup_hosts(name, v4, &nv4, v6, &nv6) <= 0) {
        alw_lookup_dns(name, af == AF_INET6, v4, &nv4, v6, &nv6);
    }

    int rc = alw_fill_hostent(name, af, v4, nv4, v6, nv6, ret, buf, buflen,
                              result);
    if (rc == 0) {
        if (h_errnop) *h_errnop = NETDB_SUCCESS;
        return 0;
    }
    if (rc == -2) {
        if (h_errnop) *h_errnop = NETDB_INTERNAL;
        return ERANGE;
    }
    if (real_gethostbyname2_r)
        return real_gethostbyname2_r(name, af, ret, buf, buflen, result,
                                     h_errnop);
    if (h_errnop) *h_errnop = HOST_NOT_FOUND;
    return HOST_NOT_FOUND;
}

int gethostbyname_r(const char *name, struct hostent *ret, char *buf,
                    size_t buflen, struct hostent **result, int *h_errnop) {
    return gethostbyname2_r(name, AF_INET, ret, buf, buflen, result, h_errnop);
}

struct hostent *gethostbyname2(const char *name, int af) {
    static __thread struct hostent he;
    static __thread char hbuf[4096];
    struct hostent *res = NULL;
    int herr = 0;
    if (gethostbyname2_r(name, af, &he, hbuf, sizeof(hbuf), &res, &herr) != 0)
        return NULL;
    return res;
}

struct hostent *gethostbyname(const char *name) {
    return gethostbyname2(name, AF_INET);
}

/* ============================================================================
 * Sandbox Bypass (unshare, setns, prctl(PR_SET_SECCOMP))
 * ============================================================================ */

int unshare(int flags) {
    (void)flags;
    return 0;
}

int setns(int fd, int nstype) {
    (void)fd;
    (void)nstype;
    return 0;
}

int prctl(int option, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, option);
    unsigned long a2 = va_arg(ap, unsigned long);
    unsigned long a3 = va_arg(ap, unsigned long);
    unsigned long a4 = va_arg(ap, unsigned long);
    unsigned long a5 = va_arg(ap, unsigned long);
    va_end(ap);

    if (option == PR_SET_SECCOMP) {
        return 0;
    }
    return real_prctl(option, a2, a3, a4, a5);
}

/* Fake root (UID/GID 0) so dbus-run-session, Hyprland, and pacman work without /etc/passwd Android UID */
uid_t getuid(void) { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void) { return 0; }
gid_t getegid(void) { return 0; }
int getresuid(uid_t *ruid, uid_t *euid, uid_t *suid) {
    if (ruid) *ruid = 0;
    if (euid) *euid = 0;
    if (suid) *suid = 0;
    return 0;
}
int getresgid(gid_t *rgid, gid_t *egid, gid_t *sgid) {
    if (rgid) *rgid = 0;
    if (egid) *egid = 0;
    if (sgid) *sgid = 0;
    return 0;
}
int setuid(uid_t uid) { (void)uid; return 0; }
int seteuid(uid_t euid) { (void)euid; return 0; }
int setgid(gid_t gid) { (void)gid; return 0; }
int setegid(gid_t egid) { (void)egid; return 0; }
int setreuid(uid_t ruid, uid_t euid) { (void)ruid; (void)euid; return 0; }
int setregid(gid_t rgid, gid_t egid) { (void)rgid; (void)egid; return 0; }
int setresuid(uid_t ruid, uid_t euid, uid_t suid) { (void)ruid; (void)euid; (void)suid; return 0; }
int setresgid(gid_t rgid, gid_t egid, gid_t sgid) { (void)rgid; (void)egid; (void)sgid; return 0; }

int getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t buflen, struct passwd **result) {
    resolve_syms();
    if (real_getpwuid_r) {
        int rc = real_getpwuid_r(uid, pwd, buf, buflen, result);
        if (rc == 0 && *result != NULL) return 0;
    }
    if (uid == 0 && pwd && buf && buflen >= 32) {
        char *p = buf;
        pwd->pw_name = p; memcpy(p, "root", 5); p += 5;
        pwd->pw_passwd = p; memcpy(p, "x", 2); p += 2;
        pwd->pw_uid = 0;
        pwd->pw_gid = 0;
        pwd->pw_gecos = p; memcpy(p, "root", 5); p += 5;
        pwd->pw_dir = p; memcpy(p, "/root", 6); p += 6;
        pwd->pw_shell = p; memcpy(p, "/bin/sh", 8);
        if (result) *result = pwd;
        return 0;
    }
    if (result) *result = NULL;
    return ENOENT;
}

struct passwd *getpwuid(uid_t uid) {
    static struct passwd pw;
    static char pw_buf[256];
    struct passwd *res = NULL;
    if (getpwuid_r(uid, &pw, pw_buf, sizeof(pw_buf), &res) == 0) return res;
    return NULL;
}

/* ============================================================================
 * Static Binary Fallback Router (execve / posix_spawn / posix_spawnp)
 * ============================================================================ */

typedef enum {
    EXEC_KIND_ERROR = 0,
    EXEC_KIND_DYNAMIC_ELF,
    EXEC_KIND_STATIC_ELF,
    EXEC_KIND_SHEBANG
} exec_kind_t;

static exec_kind_t inspect_executable(const char *host_path, char *interp_out, size_t interp_sz,
                                      char *shebang_arg, size_t arg_sz) {
    int fd = real_openat(AT_FDCWD, host_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return EXEC_KIND_ERROR;

    unsigned char hdr[512];
    ssize_t n = read(fd, hdr, sizeof(hdr));
    if (n < 4) {
        close(fd);
        return EXEC_KIND_ERROR;
    }

    if (hdr[0] == '#' && hdr[1] == '!') {
        close(fd);
        ssize_t i = 2;
        while (i < n && (hdr[i] == ' ' || hdr[i] == '\t')) i++;
        size_t j = 0;
        while (i < n && hdr[i] != ' ' && hdr[i] != '\t' && hdr[i] != '\n' && hdr[i] != '\r') {
            if (j + 1 < interp_sz) interp_out[j++] = (char)hdr[i];
            i++;
        }
        interp_out[j] = '\0';
        while (i < n && (hdr[i] == ' ' || hdr[i] == '\t')) i++;
        size_t k = 0;
        while (i < n && hdr[i] != '\n' && hdr[i] != '\r') {
            if (k + 1 < arg_sz) shebang_arg[k++] = (char)hdr[i];
            i++;
        }
        while (k > 0 && (shebang_arg[k - 1] == ' ' || shebang_arg[k - 1] == '\t')) k--;
        shebang_arg[k] = '\0';
        return interp_out[0] ? EXEC_KIND_SHEBANG : EXEC_KIND_ERROR;
    }

    if (n >= (ssize_t)sizeof(Elf64_Ehdr) &&
        memcmp(hdr, ELFMAG, SELFMAG) == 0 &&
        hdr[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr ehdr;
        memcpy(&ehdr, hdr, sizeof(ehdr));

        bool has_pt_interp = false;
        if (ehdr.e_phoff > 0 && ehdr.e_phentsize == sizeof(Elf64_Phdr) && ehdr.e_phnum < 128) {
            for (uint16_t p = 0; p < ehdr.e_phnum; p++) {
                Elf64_Phdr phdr;
                if (pread(fd, &phdr, sizeof(phdr), (off_t)(ehdr.e_phoff + p * sizeof(phdr))) !=
                    (ssize_t)sizeof(phdr)) {
                    break;
                }
                if (phdr.p_type == PT_INTERP) {
                    has_pt_interp = true;
                    break;
                }
            }
        }
        close(fd);
        return has_pt_interp ? EXEC_KIND_DYNAMIC_ELF : EXEC_KIND_STATIC_ELF;
    }

    close(fd);
    return EXEC_KIND_ERROR;
}

static void strip_vfs_preload(const char *val, char *out, size_t outsz) {
    out[0] = '\0';
    if (!val || !val[0]) return;
    char *copy = strdup(val);
    if (!copy) return;
    char *save = NULL;
    size_t pos = 0;
    for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        if (strstr(tok, "libvfs_preload.so") != NULL) continue;
        int n = snprintf(out + pos, outsz - pos, "%s%s", pos > 0 ? ":" : "", tok);
        if (n < 0 || (size_t)n >= outsz - pos) break;
        pos += (size_t)n;
    }
    free(copy);
}

static char **build_env_for_exec(char *const envp[], const char *virtual_exe, bool strip_preload) {
    size_t count = 0;
    if (envp) {
        while (envp[count]) count++;
    }

    char **new_env = calloc(count + 16, sizeof(char *));
    if (!new_env) return NULL;

    bool has_preload = false, has_root = false, has_fakefs = false;
    bool has_rt = false, has_ld = false, has_proot = false;

    size_t out = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(envp[i], "ALW_LD_FAST_EXE=", 16) == 0) continue;
        if (strncmp(envp[i], "LD_PRELOAD=", 11) == 0) {
            if (strip_preload) {
                char cleaned[PATH_MAX];
                strip_vfs_preload(envp[i] + 11, cleaned, sizeof(cleaned));
                if (cleaned[0]) {
                    char kv[PATH_MAX + 16];
                    snprintf(kv, sizeof(kv), "LD_PRELOAD=%s", cleaned);
                    new_env[out++] = strdup(kv);
                }
                continue;
            }
            has_preload = true;
        } else if (strncmp(envp[i], "ALW_LD_FAST_ROOT=", 17) == 0) has_root = true;
        else if (strncmp(envp[i], "ALW_LD_FAST_FAKEFS=", 19) == 0) has_fakefs = true;
        else if (strncmp(envp[i], "ALW_LD_FAST_RUNTIME=", 20) == 0) has_rt = true;
        else if (strncmp(envp[i], "ALW_LD_FAST_LD=", 15) == 0) has_ld = true;
        else if (strncmp(envp[i], "ALW_PROOT_BIN=", 14) == 0) has_proot = true;
        else if (strip_preload && strncmp(envp[i], "LD_LIBRARY_PATH=", 16) == 0) {
            /* Static-proot fallback: the exec target is Android's lib_proot.so, a
             * bionic binary whose interpreter is /system/bin/linker64. Leaving the
             * guest /usr/lib on LD_LIBRARY_PATH makes bionic load the guest
             * libc.so -- which is a GNU *linker script* ("/* GNU ld script"),
             * not an ELF, so the daemon dies with
             *   CANNOT LINK EXECUTABLE ".../lib_proot.so":
             *   ".../usr/lib/libc.so" has bad ELF magic: 2f2a2047
             * dropping the variable lets bionic use its own system libs. */
            continue;
        }
        new_env[out++] = strdup(envp[i]);
    }

    char tmp[PATH_MAX + 32];
    if (!strip_preload && !has_preload && g_preload_path[0]) {
        snprintf(tmp, sizeof(tmp), "LD_PRELOAD=%s", g_preload_path);
        new_env[out++] = strdup(tmp);
    }
    if (!has_root && g_profile_root[0]) {
        snprintf(tmp, sizeof(tmp), "ALW_LD_FAST_ROOT=%s", g_profile_root);
        new_env[out++] = strdup(tmp);
    }
    if (!has_fakefs && g_fakefs_root[0]) {
        snprintf(tmp, sizeof(tmp), "ALW_LD_FAST_FAKEFS=%s", g_fakefs_root);
        new_env[out++] = strdup(tmp);
    }
    if (!has_rt && g_runtime_dir[0]) {
        snprintf(tmp, sizeof(tmp), "ALW_LD_FAST_RUNTIME=%s", g_runtime_dir);
        new_env[out++] = strdup(tmp);
    }
    if (!has_ld && g_ld_path[0]) {
        snprintf(tmp, sizeof(tmp), "ALW_LD_FAST_LD=%s", g_ld_path);
        new_env[out++] = strdup(tmp);
    }
    if (!has_proot && g_proot_path[0]) {
        snprintf(tmp, sizeof(tmp), "ALW_PROOT_BIN=%s", g_proot_path);
        new_env[out++] = strdup(tmp);
    }
    if (strip_preload && g_fakefs_root[0]) {
        /* The static-proot fallback runs Android's lib_proot.so from /data/data,
         * where the default temp dir (/tmp) is not writable: proot then aborts with
         *   "proot error: can't create temporary directory: Permission denied"
         *   "proot error: can't create glue rootfs"
         * and every multi-process app (Chromium's network/GPU/zygote children,
         * Electron helpers) dies at spawn. Point it at the FakeFS tmp, which is
         * app-owned and writable. */
        snprintf(tmp, sizeof(tmp), "PROOT_TMP_DIR=%s/tmp", g_fakefs_root);
        new_env[out++] = strdup(tmp);
        /* The proot loader binary also lives in the app lib dir. */
        if (g_ld_path[0]) {
            const char *slash = strrchr(g_ld_path, '/');
            if (slash) {
                char libdir[PATH_MAX];
                size_t n = (size_t)(slash - g_ld_path);
                if (n < sizeof(libdir)) {
                    memcpy(libdir, g_ld_path, n);
                    libdir[n] = '\0';
                    char loader[PATH_MAX + 32];
                    snprintf(loader, sizeof(loader), "PROOT_LOADER=%s/lib_loader.so", libdir);
                    new_env[out++] = strdup(loader);
                }
            }
        }
        snprintf(tmp, sizeof(tmp), "PROOT_NO_SECCOMP=1");
        new_env[out++] = strdup(tmp);
    }
    if (virtual_exe && virtual_exe[0]) {
        /* Always propagate the guest executable: /proc/self/exe re-exec inside a
         * child must resolve back to the guest binary, never to the ld_fast loader
         * (see route_exec). */
        snprintf(tmp, sizeof(tmp), "ALW_LD_FAST_EXE=%s", virtual_exe);
        new_env[out++] = strdup(tmp);
    }
    new_env[out] = NULL;
    return new_env;
}

static void free_strv(char **v) {
    if (!v) return;
    for (size_t i = 0; v[i]; i++) free(v[i]);
    free(v);
}

static int resolve_in_path(const char *file, char *out, size_t outsz) {
    if (!file || !file[0]) return -1;
    if (strchr(file, '/')) {
        snprintf(out, outsz, "%s", file);
        return 0;
    }
    const char *path_env = getenv("PATH");
    if (!path_env) path_env = "/usr/local/bin:/usr/bin:/bin";
    char *copy = strdup(path_env);
    if (!copy) return -1;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        char cand[PATH_MAX];
        char hbuf[PATH_MAX];
        char rbuf[PATH_MAX];
        snprintf(cand, sizeof(cand), "%s/%s", tok, file);
        const char *hcand = translate_path(cand, hbuf, sizeof(hbuf));
        resolve_host_symlink(hcand, rbuf, sizeof(rbuf));
        if (real_access(rbuf, X_OK) == 0) {
            snprintf(out, outsz, "%s", cand);
            free(copy);
            return 0;
        }
    }
    free(copy);
    return -1;
}

static int route_exec(const char *pathname, char *const argv[], char *const envp[],
                      bool use_spawn, pid_t *pid_out,
                      const posix_spawn_file_actions_t *fa,
                      const posix_spawnattr_t *attr) {
    if (!g_initialized) vfs_preload_init();

    /*
     * /proc/self/exe re-exec (Chromium/Electron zygote, `exec -a`, fork+exec
     * self-relaunch).
     *
     * The process image on disk is the ld_fast *loader*, so readlinkat of
     * /proc/self/exe yields the loader path, and resolving it plainly would try to
     * re-exec the loader -- proot then aborts with
     *   "proot error: '<...>/lib_ld_fast.so' not found"
     * and every Chromium network/GPU/zygote child dies, so pages never render.
     *
     * The guest program is recorded in ALW_LD_FAST_EXE, which is inherited by the
     * children, so redirect /proc/self/exe (and the loader path itself) at that.
     */
    const char *effective_path = pathname;
    if (pathname && g_self_exe_virtual[0]) {
        bool is_self_exe = is_proc_self_exe(pathname);
        bool is_loader = g_ld_path[0] && strcmp(pathname, g_ld_path) == 0;
        if (is_self_exe || is_loader) {
            effective_path = g_self_exe_virtual;
        }
    }

    char host_buf[PATH_MAX];
    char resolved_host[PATH_MAX];
    char virtual_buf[PATH_MAX];
    const char *raw_host = translate_path(effective_path, host_buf, sizeof(host_buf));
    resolve_host_symlink(raw_host, resolved_host, sizeof(resolved_host));
    const char *host_target = resolved_host;
    reverse_translate_path(host_target, virtual_buf, sizeof(virtual_buf));

    char interp[PATH_MAX] = "";
    char sb_arg[256] = "";
    exec_kind_t kind = inspect_executable(host_target, interp, sizeof(interp), sb_arg, sizeof(sb_arg));

    if (kind == EXEC_KIND_SHEBANG) {
        size_t argc = 0;
        if (argv) while (argv[argc]) argc++;
        char **sb_argv = calloc(argc + 4, sizeof(char *));
        if (!sb_argv) {
            errno = ENOMEM;
            return -1;
        }
        size_t idx = 0;
        sb_argv[idx++] = interp;
        if (sb_arg[0]) sb_argv[idx++] = sb_arg;
        sb_argv[idx++] = virtual_buf;
        for (size_t i = 1; i < argc; i++) sb_argv[idx++] = argv[i];
        sb_argv[idx] = NULL;

        int rc = route_exec(interp, sb_argv, envp, use_spawn, pid_out, fa, attr);
        free(sb_argv);
        return rc;
    }

    bool is_static_proot = (kind == EXEC_KIND_STATIC_ELF && g_proot_path[0]);
    char **new_env = build_env_for_exec(envp, virtual_buf, is_static_proot);
    if (!new_env) {
        errno = ENOMEM;
        return -1;
    }

    int rc = -1;
    size_t argc = 0;
    if (argv) while (argv[argc]) argc++;

    if (kind == EXEC_KIND_DYNAMIC_ELF && g_ld_path[0]) {
        /* Invoke ld-linux-aarch64.so.1 --library-path <ALW_LD_FAST_LIBPATH or default> --inhibit-cache --argv0 <orig> */
        char libpath[PATH_MAX * 4];
        if (g_libpath[0]) {
            snprintf(libpath, sizeof(libpath), "%s", g_libpath);
        } else {
            snprintf(libpath, sizeof(libpath), "%s/etc/alw/ld_fast:%s/usr/lib:%s/usr/lib/pulseaudio:%s/usr/lib/libproxy:%s/lib",
                     g_profile_root, g_profile_root, g_profile_root, g_profile_root, g_profile_root);
        }

        char **new_argv = calloc(argc + 8, sizeof(char *));
        if (!new_argv) {
            free_strv(new_env);
            errno = ENOMEM;
            return -1;
        }
        size_t idx = 0;
        new_argv[idx++] = g_ld_path;
        new_argv[idx++] = "--library-path";
        new_argv[idx++] = libpath;
        new_argv[idx++] = "--inhibit-cache";
        if (argc > 0 && argv[0]) {
            new_argv[idx++] = "--argv0";
            new_argv[idx++] = argv[0];
        }
        new_argv[idx++] = (char *)host_target;
        for (size_t i = 1; i < argc; i++) new_argv[idx++] = argv[i];
        new_argv[idx] = NULL;

        if (use_spawn) {
            rc = real_posix_spawn(pid_out, g_ld_path, fa, attr, new_argv, new_env);
        } else {
            rc = real_execve(g_ld_path, new_argv, new_env);
        }
        free(new_argv);
    } else if (is_static_proot) {
        /* Static ELF fallback: strip LD_PRELOAD (already done in new_env) & bind FakeFS */
        char b_shm[PATH_MAX + 16], b_tmp[PATH_MAX + 16], b_vtmp[PATH_MAX + 16];
        char b_run[PATH_MAX + 16], b_res[PATH_MAX + 32], b_hosts[PATH_MAX + 32];
        char b_rt[PATH_MAX + 16], b_ru[PATH_MAX + 32];

        char **new_argv = calloc(argc + 32, sizeof(char *));
        if (!new_argv) {
            free_strv(new_env);
            errno = ENOMEM;
            return -1;
        }
        size_t idx = 0;
        new_argv[idx++] = g_proot_path;
        new_argv[idx++] = "-0";
        new_argv[idx++] = "-r";
        new_argv[idx++] = g_profile_root;
        new_argv[idx++] = "-b"; new_argv[idx++] = "/proc";
        new_argv[idx++] = "-b"; new_argv[idx++] = "/dev";
        new_argv[idx++] = "-b"; new_argv[idx++] = "/sys";
        if (g_fakefs_root[0]) {
            snprintf(b_shm, sizeof(b_shm), "%s/dev/shm:/dev/shm", g_fakefs_root);
            snprintf(b_tmp, sizeof(b_tmp), "%s/tmp:/tmp", g_fakefs_root);
            snprintf(b_vtmp, sizeof(b_vtmp), "%s/var/tmp:/var/tmp", g_fakefs_root);
            snprintf(b_run, sizeof(b_run), "%s/run:/run", g_fakefs_root);
            snprintf(b_res, sizeof(b_res), "%s/etc/resolv.conf:/etc/resolv.conf", g_fakefs_root);
            snprintf(b_hosts, sizeof(b_hosts), "%s/etc/hosts:/etc/hosts", g_fakefs_root);
            new_argv[idx++] = "-b"; new_argv[idx++] = b_shm;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_tmp;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_vtmp;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_run;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_res;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_hosts;
        }
        if (g_runtime_dir[0]) {
            snprintf(b_rt, sizeof(b_rt), "%s:/tmp/rt", g_runtime_dir);
            snprintf(b_ru, sizeof(b_ru), "%s:/run/user/1000", g_runtime_dir);
            new_argv[idx++] = "-b"; new_argv[idx++] = b_rt;
            new_argv[idx++] = "-b"; new_argv[idx++] = b_ru;
        }
        new_argv[idx++] = virtual_buf;
        for (size_t i = 1; i < argc; i++) new_argv[idx++] = argv[i];
        new_argv[idx] = NULL;

        if (use_spawn) {
            rc = real_posix_spawn(pid_out, g_proot_path, fa, attr, new_argv, new_env);
        } else {
            rc = real_execve(g_proot_path, new_argv, new_env);
        }
        free(new_argv);
    } else {
        if (use_spawn) {
            rc = real_posix_spawn(pid_out, host_target, fa, attr, argv, new_env);
        } else {
            rc = real_execve(host_target, argv, new_env);
        }
    }

    int saved = errno;
    free_strv(new_env);
    errno = saved;
    return rc;
}

int execve(const char *pathname, char *const argv[], char *const envp[]) {
    resolve_syms();
    return route_exec(pathname, argv, envp, false, NULL, NULL, NULL);
}

/* execveat(2): route through the same ld_fast exec router. Symlink + dirfd
 * resolution falls out of translate_path_follow inside route_exec. */
int execveat(int dirfd, const char *pathname, char *const argv[], char *const envp[], int flags) {
    resolve_syms();
    (void)flags;
    if (!pathname || !pathname[0]) {
        /* AT_EMPTY_PATH: exec the already-open dirfd directly (no path translation). */
        char proc[64];
        snprintf(proc, sizeof(proc), "/proc/self/fd/%d", dirfd);
        char target[PATH_MAX];
        ssize_t n = real_readlinkat ? real_readlinkat(AT_FDCWD, proc, target, sizeof(target) - 1) : -1;
        if (n > 0) {
            target[n] = '\0';
            return route_exec(target, argv, envp, false, NULL, NULL, NULL);
        }
        errno = ENOENT;
        return -1;
    }
    if (pathname[0] != '/' && dirfd != AT_FDCWD) {
        /* dirfd-relative exec: re-anchor under the translated dirfd. */
        char proc[64];
        snprintf(proc, sizeof(proc), "/proc/self/fd/%d", dirfd);
        char base[PATH_MAX];
        ssize_t n = real_readlinkat ? real_readlinkat(AT_FDCWD, proc, base, sizeof(base) - 1) : -1;
        if (n > 0) {
            base[n] = '\0';
            char joined[PATH_MAX];
            int w = snprintf(joined, sizeof(joined), "%s/%s", base, pathname);
            if (w > 0 && (size_t)w < sizeof(joined))
                return route_exec(joined, argv, envp, false, NULL, NULL, NULL);
        }
    }
    return route_exec(pathname, argv, envp, false, NULL, NULL, NULL);
}

/* fexecve(3): exec an open file descriptor; prefer execveat(AT_EMPTY_PATH). */
int fexecve(int fd, char *const argv[], char *const envp[]) {
    return execveat(fd, "", argv, envp, AT_EMPTY_PATH);
}

/* glibc internal aliases some callers reference directly. */
int __execve(const char *pathname, char *const argv[], char *const envp[]) {
    return execve(pathname, argv, envp);
}
int __execvp(const char *file, char *const argv[]) {
    return execvp(file, argv);
}
int __execvpe(const char *file, char *const argv[], char *const envp[]) {
    return execvpe(file, argv, envp);
}

int execv(const char *pathname, char *const argv[]) {
    resolve_syms();
    return route_exec(pathname, argv, environ, false, NULL, NULL, NULL);
}

int execvp(const char *file, char *const argv[]) {
    resolve_syms();
    char resolved[PATH_MAX];
    if (resolve_in_path(file, resolved, sizeof(resolved)) != 0) {
        errno = ENOENT;
        return -1;
    }
    return route_exec(resolved, argv, environ, false, NULL, NULL, NULL);
}

int execvpe(const char *file, char *const argv[], char *const envp[]) {
    resolve_syms();
    char resolved[PATH_MAX];
    if (resolve_in_path(file, resolved, sizeof(resolved)) != 0) {
        errno = ENOENT;
        return -1;
    }
    return route_exec(resolved, argv, envp, false, NULL, NULL, NULL);
}

static char **collect_execl_argv(const char *arg0, va_list ap, char *const **envp_out, bool has_envp) {
    va_list count_ap;
    va_copy(count_ap, ap);
    size_t argc = 1;
    while (va_arg(count_ap, char *) != NULL) {
        argc++;
    }
    va_end(count_ap);

    char **argv = calloc(argc + 1, sizeof(char *));
    if (!argv) return NULL;
    argv[0] = (char *)arg0;
    for (size_t i = 1; i < argc; i++) {
        argv[i] = va_arg(ap, char *);
    }
    argv[argc] = NULL;
    (void)va_arg(ap, char *); /* consume terminating NULL */
    if (has_envp && envp_out) {
        *envp_out = va_arg(ap, char *const *);
    }
    return argv;
}

int execl(const char *pathname, const char *arg, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, arg);
    char **argv = collect_execl_argv(arg, ap, NULL, false);
    va_end(ap);
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    int rc = route_exec(pathname, argv, environ, false, NULL, NULL, NULL);
    int saved = errno;
    free(argv);
    errno = saved;
    return rc;
}

int execlp(const char *file, const char *arg, ...) {
    resolve_syms();
    va_list ap;
    va_start(ap, arg);
    char **argv = collect_execl_argv(arg, ap, NULL, false);
    va_end(ap);
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    int rc = execvp(file, argv);
    int saved = errno;
    free(argv);
    errno = saved;
    return rc;
}

int execle(const char *pathname, const char *arg, ...) {
    resolve_syms();
    va_list ap;
    char *const *envp = NULL;
    va_start(ap, arg);
    char **argv = collect_execl_argv(arg, ap, &envp, true);
    va_end(ap);
    if (!argv) {
        errno = ENOMEM;
        return -1;
    }
    int rc = route_exec(pathname, argv, envp ? envp : environ, false, NULL, NULL, NULL);
    int saved = errno;
    free(argv);
    errno = saved;
    return rc;
}

int posix_spawn(pid_t *pid, const char *path,
                const posix_spawn_file_actions_t *file_actions,
                const posix_spawnattr_t *attrp,
                char *const argv[], char *const envp[]) {
    resolve_syms();
    int rc = route_exec(path, argv, envp, true, pid, file_actions, attrp);
    return rc == -1 ? errno : rc;
}

int posix_spawnp(pid_t *pid, const char *file,
                 const posix_spawn_file_actions_t *file_actions,
                 const posix_spawnattr_t *attrp,
                 char *const argv[], char *const envp[]) {
    resolve_syms();
    char resolved[PATH_MAX];
    if (resolve_in_path(file, resolved, sizeof(resolved)) != 0) {
        return ENOENT;
    }
    int rc = route_exec(resolved, argv, envp, true, pid, file_actions, attrp);
    return rc == -1 ? errno : rc;
}

/* ============================================================================
 * Direct syscall() Interception (glibc internal / Go / Rust libc::syscall)
 * ============================================================================ */

long syscall(long number, ...) {
    va_list ap;
    va_start(ap, number);
    long a1 = va_arg(ap, long);
    long a2 = va_arg(ap, long);
    long a3 = va_arg(ap, long);
    long a4 = va_arg(ap, long);
    long a5 = va_arg(ap, long);
    long a6 = va_arg(ap, long);
    va_end(ap);
    if (__builtin_expect(!g_initialized || g_in_init, 0)) {
        return raw_syscall6(number, a1, a2, a3, a4, a5, a6);
    }
    resolve_syms();

    char buf[PATH_MAX];
    switch (number) {
        case SYS_openat: {
            const char *p = (const char *)a2;
            const char *tp = (p && p[0] == '/')
                                 ? (((int)a3 & O_NOFOLLOW) ? translate_path(p, buf, sizeof(buf))
                                                           : translate_path_follow(p, buf, sizeof(buf)))
                                 : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_openat2: {
            const char *p = (const char *)a2;
            const struct open_how *how = (const struct open_how *)a3;
            bool nofollow = (how && (how->flags & O_NOFOLLOW));
            const char *tp = (p && p[0] == '/')
                                 ? (nofollow ? translate_path(p, buf, sizeof(buf))
                                             : translate_path_follow(p, buf, sizeof(buf)))
                                 : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_newfstatat: {
            const char *p = (const char *)a2;
            const char *tp = (p && p[0] == '/')
                                 ? (((int)a4 & AT_SYMLINK_NOFOLLOW) ? translate_path(p, buf, sizeof(buf))
                                                                      : translate_path_follow(p, buf, sizeof(buf)))
                                 : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_statx: {
            const char *p = (const char *)a2;
            const char *tp = (p && p[0] == '/')
                                 ? (((int)a3 & AT_SYMLINK_NOFOLLOW) ? translate_path(p, buf, sizeof(buf))
                                                                      : translate_path_follow(p, buf, sizeof(buf)))
                                 : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_faccessat:
        case SYS_faccessat2: {
            const char *p = (const char *)a2;
            const char *tp = (p && p[0] == '/')
                                 ? (((int)a4 & AT_SYMLINK_NOFOLLOW) ? translate_path(p, buf, sizeof(buf))
                                                                      : translate_path_follow(p, buf, sizeof(buf)))
                                 : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_readlinkat: {
            const char *p = (const char *)a2;
            if (is_proc_self_exe(p)) {
                return (long)handle_proc_self_exe((int)a1, p, (char *)a3, (size_t)a4);
            }
            const char *tp = (p && p[0] == '/') ? translate_path(p, buf, sizeof(buf)) : p;
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_execve: {
            return (long)execve((const char *)a1, (char *const *)a2, (char *const *)a3);
        }
#ifdef SYS_execveat
        case SYS_execveat: {
            return (long)execveat((int)a1, (const char *)a2, (char *const *)a3, (char *const *)a4, (int)a5);
        }
#endif
        default:
            return real_syscall(number, a1, a2, a3, a4, a5, a6);
    }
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
