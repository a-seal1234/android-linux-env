#include "vfs_internal.h"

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

int alw_ioctl_swallow(unsigned long request) {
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

void alw_pgrp_set_locked(int fd, pid_t pgrp) {
    for (size_t i = 0; i < g_num_pgrp_fds; i++) {
        if (g_pgrp_table[i].fd == fd) { g_pgrp_table[i].pgrp = pgrp; return; }
    }
    if (g_num_pgrp_fds < ALW_MAX_PGRP_FDS) {
        g_pgrp_table[g_num_pgrp_fds].fd = fd;
        g_pgrp_table[g_num_pgrp_fds].pgrp = pgrp;
        g_num_pgrp_fds++;
    }
}

pid_t alw_pgrp_for_fd(int fd) {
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

