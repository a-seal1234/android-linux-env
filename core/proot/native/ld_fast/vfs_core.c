#include "vfs_internal.h"

char g_profile_root[PATH_MAX] = "";
char g_fakefs_root[PATH_MAX] = "";
char g_runtime_dir[PATH_MAX] = "";
char g_ld_path[PATH_MAX] = "";
char g_libpath[PATH_MAX * 4] = "";
char g_proot_path[PATH_MAX] = "";
char g_preload_path[PATH_MAX] = "";
char g_self_exe_virtual[PATH_MAX] = "";

size_t g_profile_root_len = 0;
mount_entry_t g_mounts[MAX_MOUNTS];
size_t g_num_mounts = 0;
bool g_initialized = false;
pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
__thread bool g_in_init = false;

/* TASK-054: /data/user/0 and /data/data are the same tree (the former is a
 * symlink to the latter). The app exports ALW_LD_FAST_* with the /data/user/0
 * spelling, but glibc's realpath() resolves symlinks and returns /data/data —
 * so reverse_translate_path() must match both spellings or host paths leak
 * into the guest as "virtual" paths (Hyprland's -c canonical check then
 * stats <rootfs>/data/data/... -> ENOENT -> "not a regular file"). */
static void alw_alt_app_spelling(const char *path, char *alt, size_t bufsz) {
    if (strncmp(path, "/data/user/0", 12) == 0) {
        snprintf(alt, bufsz, "/data/data%s", path + 12);
    } else if (strncmp(path, "/data/data", 10) == 0) {
        snprintf(alt, bufsz, "/data/user/0%s", path + 10);
    } else {
        alt[0] = '\0';
    }
}

/* TASK-058: exported (was static) — the SIGSYS dispatcher's async-safe
 * reverse translation needs the alternate-spelling prefixes too. */
char g_profile_root_alt[PATH_MAX];
char g_fakefs_root_alt[PATH_MAX];


/* Original libc function pointers */
long (*real_syscall)(long, ...) = NULL;
int (*real_open)(const char *, int, ...) = NULL;
int (*real_open64)(const char *, int, ...) = NULL;
int (*real_openat)(int, const char *, int, ...) = NULL;
int (*real_openat64)(int, const char *, int, ...) = NULL;
FILE *(*real_fopen)(const char *, const char *) = NULL;
FILE *(*real_fopen64)(const char *, const char *) = NULL;
FILE *(*real_freopen)(const char *, const char *, FILE *) = NULL;
FILE *(*real_freopen64)(const char *, const char *, FILE *) = NULL;
FILE *(*real_setmntent)(const char *, const char *) = NULL;
FILE *(*real_fdopen)(int, const char *) = NULL;
DIR *(*real_opendir)(const char *) = NULL;
DIR *(*real_fdopendir)(int) = NULL;
struct dirent *(*real_readdir)(DIR *) = NULL;
struct dirent64 *(*real_readdir64)(DIR *) = NULL;
int (*real_scandir)(const char *, struct dirent ***,
                           int (*)(const struct dirent *),
                           int (*)(const struct dirent **, const struct dirent **)) = NULL;
int (*real_scandir64)(const char *, struct dirent64 ***,
                             int (*)(const struct dirent64 *),
                             int (*)(const struct dirent64 **, const struct dirent64 **)) = NULL;
void *(*real_dlopen)(const char *, int) = NULL;
char *(*real_realpath)(const char *, char *) = NULL;
char *(*real_canonicalize_file_name)(const char *) = NULL;
int (*real_newfstatat)(int, const char *, struct stat *, int) = NULL;
int (*real_fstatat)(int, const char *, struct stat *, int) = NULL;
int (*real_fstatat64)(int, const char *, struct stat64 *, int) = NULL;
int (*real_statx)(int, const char *, int, unsigned int, struct statx *) = NULL;
int (*real_faccessat)(int, const char *, int, int) = NULL;
int (*real_faccessat2)(int, const char *, int, int) = NULL;
int (*real_access)(const char *, int) = NULL;
ssize_t (*real_readlink)(const char *, char *, size_t) = NULL;
ssize_t (*real_readlinkat)(int, const char *, char *, size_t) = NULL;
char *(*real_getcwd)(char *, size_t) = NULL;
int (*real_chdir)(const char *) = NULL;
int (*real_mkdirat)(int, const char *, mode_t) = NULL;
int (*real_mkdir)(const char *, mode_t) = NULL;
int (*real_unlinkat)(int, const char *, int) = NULL;
int (*real_unlink)(const char *) = NULL;
int (*real_rmdir)(const char *) = NULL;
int (*real_truncate)(const char *, off_t) = NULL;
int (*real_inotify_add_watch)(int, const char *, uint32_t) = NULL;
int (*real_renameat)(int, const char *, int, const char *) = NULL;
int (*real_renameat2)(int, const char *, int, const char *, unsigned int) = NULL;
int (*real_rename)(const char *, const char *) = NULL;
int (*real_mkstemp)(char *) = NULL;
int (*real_mkstemp64)(char *) = NULL;
int (*real_mkstemps)(char *, int) = NULL;
int (*real_mkstemps64)(char *, int) = NULL;
int (*real_mkostemp)(char *, int) = NULL;
int (*real_mkostemp64)(char *, int) = NULL;
char *(*real_mkdtemp)(char *) = NULL;
int (*real_bind)(int, const struct sockaddr *, socklen_t) = NULL;
int (*real_connect)(int, const struct sockaddr *, socklen_t) = NULL;
int (*real_getsockname)(int, struct sockaddr *, socklen_t *) = NULL;
int (*real_getpeername)(int, struct sockaddr *, socklen_t *) = NULL;
ssize_t (*real_sendmsg)(int, const struct msghdr *, int) = NULL;
int (*real_getsockopt)(int, int, int, void *, socklen_t *) = NULL;
ssize_t (*real_sendto)(int, const void *, size_t, int, const struct sockaddr *, socklen_t) = NULL;
int (*real_socket)(int, int, int) = NULL;
ssize_t (*real_recvfrom)(int, void *, size_t, int, const struct sockaddr *,
                                socklen_t *) = NULL;
int (*real_getaddrinfo)(const char *, const char *, const struct addrinfo *,
                               struct addrinfo **) = NULL;
void (*real_freeaddrinfo)(struct addrinfo *) = NULL;
int (*real_gethostbyname_r)(const char *, struct hostent *, char *, size_t,
                                   struct hostent **, int *) = NULL;
int (*real_gethostbyname2_r)(const char *, int, struct hostent *, char *, size_t,
                                    struct hostent **, int *) = NULL;
struct hostent *(*real_gethostbyname)(const char *) = NULL;
struct hostent *(*real_gethostbyname2)(const char *, int) = NULL;
int (*real_prctl)(int, ...) = NULL;
int (*real_clone)(int (*)(void *), void *, int, void *, ...) = NULL;
int (*real_capset)(cap_user_header_t, const cap_user_data_t) = NULL;
int (*real_sigaction)(int, const struct sigaction *, struct sigaction *) = NULL;
alw_sighandler_t (*real_signal)(int, alw_sighandler_t) = NULL;
int (*real_sigprocmask)(int, const sigset_t *, sigset_t *) = NULL;
int (*real_pthread_sigmask)(int, const sigset_t *, sigset_t *) = NULL;
int (*real_getpwuid_r)(uid_t, struct passwd *, char *, size_t, struct passwd **) = NULL;
int (*real_fstat)(int, struct stat *) = NULL;
int (*real_fstat64)(int, struct stat64 *) = NULL;
int (*real_statvfs)(const char *, struct statvfs *) = NULL;
int (*real_statvfs64)(const char *, struct statvfs *) = NULL;
int (*real_statfs)(const char *, struct statfs *) = NULL;
int (*real_statfs64)(const char *, struct statfs *) = NULL;
int (*real_ioctl)(int, unsigned long, ...) = NULL;
void *(*real_mmap)(void *, size_t, int, int, int, off_t) = NULL;
void *(*real_mmap64)(void *, size_t, int, int, int, off64_t) = NULL;
int (*real_close)(int) = NULL;
int (*real_dup)(int) = NULL;
int (*real_dup2)(int, int) = NULL;
int (*real_dup3)(int, int, int) = NULL;
int (*real_fcntl)(int, int, ...) = NULL;
int (*real_fcntl64)(int, int, ...) = NULL;
int (*real_execve)(const char *, char *const[], char *const[]) = NULL;
int (*real_posix_spawn)(pid_t *, const char *,
                               const posix_spawn_file_actions_t *,
                               const posix_spawnattr_t *,
                               char *const[], char *const[]) = NULL;
int (*real_posix_spawnp)(pid_t *, const char *,
                                const posix_spawn_file_actions_t *,
                                const posix_spawnattr_t *,
                                char *const[], char *const[]) = NULL;

static void strip_trailing_slash(char *s) {
    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/') {
        s[--len] = '\0';
    }
}

void add_mount(const char *guest_prefix, const char *host_prefix, mount_kind_t kind) {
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

void resolve_syms(void) {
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
    real_truncate = dlsym(RTLD_NEXT, "truncate");
    real_inotify_add_watch = dlsym(RTLD_NEXT, "inotify_add_watch");
    real_renameat = dlsym(RTLD_NEXT, "renameat");
    real_renameat2 = dlsym(RTLD_NEXT, "renameat2");
    real_rename = dlsym(RTLD_NEXT, "rename");
    real_mkstemp = dlsym(RTLD_NEXT, "mkstemp");
    real_mkstemps = dlsym(RTLD_NEXT, "mkstemps");
    real_mkostemp = dlsym(RTLD_NEXT, "mkostemp");
    real_mkdtemp = dlsym(RTLD_NEXT, "mkdtemp");
    real_bind = dlsym(RTLD_NEXT, "bind");
    real_connect = dlsym(RTLD_NEXT, "connect");
    real_getsockname = dlsym(RTLD_NEXT, "getsockname");
    real_getpeername = dlsym(RTLD_NEXT, "getpeername");
    real_sendmsg = dlsym(RTLD_NEXT, "sendmsg");
    real_getsockopt = dlsym(RTLD_NEXT, "getsockopt");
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
    real_clone = dlsym(RTLD_NEXT, "clone");
    real_capset = dlsym(RTLD_NEXT, "capset");
    real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    real_signal = dlsym(RTLD_NEXT, "signal");
    real_sigprocmask = dlsym(RTLD_NEXT, "sigprocmask");
    real_pthread_sigmask = dlsym(RTLD_NEXT, "pthread_sigmask");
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
#ifdef __aarch64__
    /* TASK-058 Phase 2: our own RET_TRAP filter's SIGSYS carries
     * VFS_TRAP_MAGIC in si_errno (si_code == SYS_SECCOMP) — dispatch it to
     * the VFS translation handler. Any other SIGSYS (Android Zygote domain
     * blocks, app-domain seccomp) keeps the historical -ENOSYS behavior. */
    if (ctx && info && g_vfs_seccomp_active &&
        info->si_code == SYS_SECCOMP && info->si_errno == VFS_TRAP_MAGIC) {
        vfs_seccomp_dispatch(info, (ucontext_t *)ctx);
        return;
    }
    if (ctx) {
        ucontext_t *uc = (ucontext_t *)ctx;
        uc->uc_mcontext.regs[0] = (unsigned long long)(-ENOSYS);
    }
#else
    (void)info;
    (void)ctx;
#endif
}

static void install_sigsys_handler(void) {
    if (!real_sigaction) {
        real_sigaction = dlsym(RTLD_NEXT, "sigaction");
    }
    if (!real_sigprocmask) {
        real_sigprocmask = dlsym(RTLD_NEXT, "sigprocmask");
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sigsys_enosys_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    if (real_sigaction) {
        real_sigaction(SIGSYS, &sa, NULL);
    }
    if (real_sigprocmask) {
        sigset_t unblk;
        sigemptyset(&unblk);
        sigaddset(&unblk, SIGSYS);
        real_sigprocmask(SIG_UNBLOCK, &unblk, NULL);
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

alw_sighandler_t signal(int signum, alw_sighandler_t handler) {
    if (!real_signal) {
        real_signal = dlsym(RTLD_NEXT, "signal");
    }
    if (!real_signal) {
        errno = ENOSYS;
        return SIG_ERR;
    }
    if (signum == SIGSYS && handler != SIG_IGN) {
        return SIG_DFL;
    }
    return real_signal(signum, handler);
}

int sigprocmask(int how, const sigset_t *set, sigset_t *oldset) {
    if (!real_sigprocmask) {
        real_sigprocmask = dlsym(RTLD_NEXT, "sigprocmask");
    }
    if (!real_sigprocmask) {
        errno = ENOSYS;
        return -1;
    }
    if (set && (how == SIG_BLOCK || how == SIG_SETMASK) && sigismember(set, SIGSYS) == 1) {
        sigset_t clean = *set;
        sigdelset(&clean, SIGSYS);
        return real_sigprocmask(how, &clean, oldset);
    }
    return real_sigprocmask(how, set, oldset);
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset) {
    if (!real_pthread_sigmask) {
        real_pthread_sigmask = dlsym(RTLD_NEXT, "pthread_sigmask");
    }
    if (!real_pthread_sigmask) {
        return ENOSYS;
    }
    if (set && (how == SIG_BLOCK || how == SIG_SETMASK) && sigismember(set, SIGSYS) == 1) {
        sigset_t clean = *set;
        sigdelset(&clean, SIGSYS);
        return real_pthread_sigmask(how, &clean, oldset);
    }
    return real_pthread_sigmask(how, set, oldset);
}

__attribute__((constructor(101)))
void vfs_preload_init(void) {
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

    /* TASK-054: cache alternate app-tree spellings for reverse_translate_path */
    alw_alt_app_spelling(g_profile_root, g_profile_root_alt, sizeof(g_profile_root_alt));
    alw_alt_app_spelling(g_fakefs_root, g_fakefs_root_alt, sizeof(g_fakefs_root_alt));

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

            /* TASK-054: PCI-less SoC — /proc/bus/pci/devices is root-owned and
             * EACCES for the app domain, which makes gfxtest's get_pci_status
             * pre-check abort ("pcilib: Cannot open /proc/bus/pci/devices" ->
             * exit 1 -> FEATURE_FAILURE_GLXTEST_FAILED -> gfxVars blocklists
             * HW decode) BEFORE any EGL/DRM probe. Rewrite /proc/bus/pci to
             * the staged FakeFS dir (empty world-readable devices file, 0444)
             * so the pre-check sees "no PCI bus" gracefully instead. The
             * longest-prefix match (cmp_mount_desc) beats the /proc
             * MOUNT_PASSTHROUGH entry registered below. Conditional on the
             * host node being unreadable, mirroring the synthetic proc nodes. */
            if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)"/proc/bus/pci/devices", R_OK, 0, 0, 0) != 0) {
                char pci_dir[PATH_MAX], pci_dev[PATH_MAX];
                snprintf(pci_dir, sizeof(pci_dir), "%s/proc", g_fakefs_root);
                raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)pci_dir, 0755, 0, 0, 0);
                snprintf(pci_dir, sizeof(pci_dir), "%s/proc/bus", g_fakefs_root);
                raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)pci_dir, 0755, 0, 0, 0);
                snprintf(pci_dir, sizeof(pci_dir), "%s/proc/bus/pci", g_fakefs_root);
                raw_syscall6(SYS_mkdirat, AT_FDCWD, (long)pci_dir, 0755, 0, 0, 0);
                snprintf(pci_dev, sizeof(pci_dev), "%s/proc/bus/pci/devices", g_fakefs_root);
                if (raw_syscall6(SYS_faccessat, AT_FDCWD, (long)pci_dev, F_OK, 0, 0, 0) != 0) {
                    int pfd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)pci_dev,
                                               O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0444, 0, 0);
                    if (pfd >= 0) {
                        raw_syscall6(SYS_close, pfd, 0, 0, 0, 0, 0);
                    }
                }
                raw_syscall6(SYS_fchmodat, AT_FDCWD, (long)pci_dev, 0444, 0, 0, 0);
                snprintf(tmp_buf, sizeof(tmp_buf), "%s/proc/bus/pci", g_fakefs_root);
                add_mount("/proc/bus/pci", tmp_buf, MOUNT_REWRITE);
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
        /* Android shared-storage alias: /mnt/sdcard is the classic external
         * storage mountpoint. Without this rewrite it falls through to the
         * rootfs default (<rootfs>/mnt/sdcard/...) and 404s for every Linux
         * app. Rewrite to /storage/emulated/0, which then matches the
         * /storage passthrough entry above. Verified on-device 2026-12-07. */
        add_mount("/mnt/sdcard", "/storage/emulated/0", MOUNT_REWRITE);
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

bool prefix_match(const char *path, const char *prefix, size_t plen) {
    if (strncmp(path, prefix, plen) != 0) return false;
    return path[plen] == '\0' || path[plen] == '/';
}

const char *translate_path(const char *path, char *buf, size_t bufsz) {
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

void resolve_host_symlink(const char *host_path, char *out, size_t outsz) {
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

const char *translate_path_follow(const char *path, char *buf, size_t bufsz) {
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

void reverse_translate_path(const char *host_path, char *out, size_t outsz) {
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
    /* TASK-054: alternate-spelling retry (/data/data <-> /data/user/0). */
    if (g_profile_root_alt[0] && prefix_match(host_path, g_profile_root_alt, strlen(g_profile_root_alt))) {
        const char *rest = host_path + strlen(g_profile_root_alt);
        snprintf(out, outsz, "%s", rest[0] ? rest : "/");
        return;
    }
    if (g_fakefs_root_alt[0] &&
        prefix_match(host_path, g_fakefs_root_alt, strlen(g_fakefs_root_alt))) {
        const char *rest = host_path + strlen(g_fakefs_root_alt);
        snprintf(out, outsz, "%s", rest[0] ? rest : "/");
        return;
    }
    snprintf(out, outsz, "%s", host_path);
}

bool is_proc_self_exe(const char *path) {
    if (!path) return false;
    if (strcmp(path, "/proc/self/exe") == 0) return true;
    char pid_exe[64];
    snprintf(pid_exe, sizeof(pid_exe), "/proc/%d/exe", (int)getpid());
    return strcmp(path, pid_exe) == 0;
}

/* TASK-057 Phase 1: /proc/{self,<pid>}/fd[/<n>] and /proc/{self,<pid>}/cwd
 * readlink targets resolve to HOST paths (the kernel returns the real
 * symlink target), leaking the app-data rootfs prefix into the guest
 * (matrix §4 "/proc/self/fd", "/proc/self/cwd" row). The readlink hooks
 * reverse-translate such results; this predicate gates that step. Matches
 * exactly: /proc/self/fd, /proc/<pid>/fd, /proc/self/fd/<n>,
 * /proc/<pid>/fd/<n>, /proc/self/cwd, /proc/<pid>/cwd (n = decimal digits).
 * /proc/self/fdinfo, /proc/<pid>/exe and /proc/<pid>/ns/ subtrees do NOT
 * match. */
bool is_proc_fd_or_cwd_path(const char *path) {
    if (!path || strncmp(path, "/proc/", 6) != 0) return false;
    const char *p = path + 6;
    if (strncmp(p, "self", 4) == 0) {
        p += 4;
    } else {
        if ((*p < '0') || (*p > '9')) return false;
        while ((*p >= '0') && (*p <= '9')) p++;
    }
    if (*p != '/') return false;
    p++;
    if (strncmp(p, "fd", 2) == 0) {
        p += 2;
        if (*p == '\0') return true; /* the fd directory itself */
        if (*p != '/') return false; /* e.g. fdinfo — not our concern */
        p++;
        if ((*p < '0') || (*p > '9')) return false;
        while ((*p >= '0') && (*p <= '9')) p++;
        return (*p == '\0');
    }
    return (strncmp(p, "cwd", 3) == 0) && (p[3] == '\0');
}

ssize_t handle_proc_self_exe(int dirfd, const char *pathname, char *buf, size_t bufsiz) {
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

