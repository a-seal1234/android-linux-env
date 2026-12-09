#include "vfs_internal.h"

/* ============================================================================
 * TASK-058 Phase 2: selective SECCOMP_RET_TRAP -> SIGSYS for raw inline
 * `svc #0` callers (Bun/opencode class) — matrix §10 Phase 2.
 *
 * The Bun-class split-brain (TASK-055 addendum §3): raw statx/openat bypass
 * every PLT hook and see the HOST view (ENOENT), while PLT mkdir sees the
 * GUEST view (EEXIST) -> unhandled PlatformError. A seccomp-BPF filter
 * traps the raw-syscall set with SECCOMP_RET_TRAP|VFS_TRAP_MAGIC; the
 * sigsys handler disambiguates the magic (si_code == SYS_SECCOMP &&
 * si_errno == VFS_TRAP_MAGIC — host-verified 2026-12-09) and the
 * async-signal-safe dispatcher below translates/forges and resumes.
 *
 * Design invariants:
 *  - Activation is env-gated (ALW_LD_FAST_SECCOMP=1) for clean A/B; the
 *    router auto-enable for the Bun class is a post-probe follow-up.
 *  - The BPF filter ALLOWs any syscall whose instruction pointer sits in
 *    libvfs_preload.so / libc / ld / lib_ld_fast — zero PLT-path overhead,
 *    no double translation, and no self-trap when the handler (or the
 *    install path) issues raw syscalls.
 *  - The handler never depends on kernel re-execution semantics: it
 *    executes the real syscall itself via vfs_raw_syscall6 (IP-bypassed)
 *    and writes the raw result to regs[0]. The signal frame's PC is NOT
 *    adjusted: on-device measurement (kernel 6.6.118) shows the saved PC
 *    already points past the trapped SVC, so sigreturn resumes at the
 *    next instruction by itself.
 *  - Async-signal-safe: stack buffers + vfs_raw_syscall6 + hand-rolled
 *    bounded string ops only. No malloc/stdio/snprintf in dispatch.
 * ============================================================================ */

bool g_vfs_seccomp_active = false;

/* ============================================================================
 * Raw syscall helper (noinline: the IP must stay inside our PT_LOAD range
 * for the filter's bypass to cover it)
 * ============================================================================ */

__attribute__((noinline))
long vfs_raw_syscall6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
#ifdef __aarch64__
    register long x8 __asm__("x8") = nr;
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
    /* RAW kernel result — no errno conversion (unlike the raw_syscall6
     * static inline in vfs_internal.h): the SIGSYS dispatcher needs the
     * -errno convention to forge regs[0]. */
    return x0;
#else
    (void)nr; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return -1;
#endif
}

#ifdef __aarch64__

#include <link.h> /* dl_iterate_phdr / struct dl_phdr_info */

#ifdef ALW_SECCOMP_DEBUG
/* TASK-058 debug (build-gated with -DALW_SECCOMP_DEBUG; runtime-gated by
 * ALW_LD_FAST_SECCOMP_DEBUG): raw-write hex log of the dispatch's view of
 * the signal frame — used to pin the arm64 saved-PC semantics on-device. */
static bool g_seccomp_dbg = false;
static void seccomp_dbg_log(const char *tag, unsigned long a, unsigned long b,
                            unsigned long c) {
    static const char H[] = "0123456789abcdef";
    char line[128];
    int n = 0;
    while (*tag && n < 40) line[n++] = *tag++;
    line[n++] = ':';
    unsigned long v[3] = {a, b, c};
    for (int i = 0; i < 3; i++) {
        line[n++] = ' ';
        unsigned long x = v[i];
        char tmp[16];
        for (int j = 15; j >= 0; j--) { tmp[j] = H[x & 0xf]; x >>= 4; }
        for (int j = 0; j < 16; j++) line[n++] = tmp[j];
    }
    line[n++] = '\n';
    vfs_raw_syscall6(SYS_write, 2, (long)line, (long)n, 0, 0, 0);
}
#endif

/* ============================================================================
 * IP-range bypass collection (dl_iterate_phdr at init)
 * ============================================================================ */

typedef struct {
    uintptr_t lo;
    uintptr_t hi;    /* exclusive */
    uint32_t lo32;   /* lo & 0xffffffff */
    uint32_t hi32;   /* (hi-1) >> 32 — equality prefix */
    uint32_t hi32lo; /* (hi-1) & 0xffffffff — inclusive upper */
} vfs_ip_range_t;

#define ALW_MAX_BYPASS_RANGES 8
static vfs_ip_range_t g_bypass_ranges[ALW_MAX_BYPASS_RANGES];
static int g_num_bypass_ranges = 0;
static bool g_preload_range_found = false;

struct alw_phdr_ctx {
    const void *anchor; /* address inside libvfs_preload.so (robust match) */
};

static int alw_collect_ranges_cb(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size;
    const struct alw_phdr_ctx *ctx = (const struct alw_phdr_ctx *)data;
    uintptr_t base = (uintptr_t)info->dlpi_addr;
    uintptr_t anchor = (uintptr_t)ctx->anchor;
    bool match = false;

    /* libvfs_preload.so: identified by an anchor address inside it —
     * robust against path/soname differences. */
    for (uint16_t i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type != PT_LOAD) continue;
        uintptr_t seg_lo = base + info->dlpi_phdr[i].p_vaddr;
        uintptr_t seg_hi = seg_lo + info->dlpi_phdr[i].p_memsz;
        if (anchor >= seg_lo && anchor < seg_hi) {
            match = true;
            break;
        }
    }

    /* libc / dynamic loader / LD_FAST loader: name match. */
    if (!match && info->dlpi_name && info->dlpi_name[0]) {
        const char *n = info->dlpi_name;
        if (strstr(n, "libc.so") || strstr(n, "libc-") ||
            strstr(n, "ld-linux") || strstr(n, "ld-android") ||
            strstr(n, "lib_ld_fast") || strstr(n, "/ld.so.") ||
            strstr(n, "/ld-")) {
            match = true;
        }
    }
    if (!match) return 0;

    /* Merge the DSO's PT_LOAD segments into one range. */
    uintptr_t lo = (uintptr_t)-1;
    uintptr_t hi = 0;
    for (uint16_t i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type != PT_LOAD) continue;
        uintptr_t seg_lo = base + info->dlpi_phdr[i].p_vaddr;
        uintptr_t seg_hi = seg_lo + info->dlpi_phdr[i].p_memsz;
        if (seg_lo < lo) lo = seg_lo;
        if (seg_hi > hi) hi = seg_hi;
    }
    if (lo == (uintptr_t)-1 || hi <= lo) return 0;
    /* The lo32/hi32 filter check assumes the range stays inside one 4GB
     * window (DSO mappings never cross one); skip anything else. */
    if ((lo >> 32) != ((hi - 1) >> 32)) return 0;

    if (g_num_bypass_ranges < ALW_MAX_BYPASS_RANGES) {
        g_bypass_ranges[g_num_bypass_ranges].lo = lo;
        g_bypass_ranges[g_num_bypass_ranges].hi = hi;
        g_bypass_ranges[g_num_bypass_ranges].lo32 = (uint32_t)lo;
        g_bypass_ranges[g_num_bypass_ranges].hi32 = (uint32_t)((hi - 1) >> 32);
        g_bypass_ranges[g_num_bypass_ranges].hi32lo = (uint32_t)(hi - 1);
        g_num_bypass_ranges++;
        if (anchor >= lo && anchor < hi) g_preload_range_found = true;
    }
    return 0;
}

/* ============================================================================
 * BPF filter generation (UAPI-compatible cBPF, self-contained structs)
 *
 * Layout (all jump offsets computed from the final indices):
 *   [0]      ld arch
 *   [1]      jeq #AUDIT_ARCH_AARCH64, jt=0, jf=allow   (mismatch -> ALLOW)
 *   [2..)    per-range blocks (6 insns each):
 *              ld ip_hi; jeq #hi32, jf=next
 *              ld ip_lo; jge #lo32, jf=next            (unsigned — verified)
 *              jgt #hi32lo, jt=next                    ; else in range
 *              ret ALLOW
 *   [..]     ld nr
 *            jeq #trap_set[i], jt=trap  (x20)
 *            ret ALLOW          <- fall-through: not trapped, not bypassed
 *            ret TRAP|MAGIC     <- jump target
 * ============================================================================ */

struct alw_bpf_insn {
    uint16_t code;
    uint8_t jt, jf;
    int32_t k;
};
struct alw_bpf_prog {
    uint16_t len;
    struct alw_bpf_insn *insns;
};

/* linux/filter.h opcode values (host-verified against kernel acceptance
 * 2026-12-09; kept local to avoid header-version surprises). */
#define ALW_BPF_LD_W_ABS 0x20   /* BPF_LD|BPF_W|BPF_ABS */
#define ALW_BPF_JMP_JEQ_K 0x15  /* BPF_JMP|BPF_JEQ|BPF_K */
#define ALW_BPF_JMP_JGT_K 0x25  /* BPF_JMP|BPF_JGT|BPF_K */
#define ALW_BPF_JMP_JGE_K 0x35  /* BPF_JMP|BPF_JGE|BPF_K */
#define ALW_BPF_RET_A 0x06      /* BPF_RET|BPF_A */

/* seccomp_data field offsets (uapi/linux/seccomp.h):
 * nr @0, arch @4, instruction_pointer @8 (lo32 @8, hi32 @12, LE). */
#define ALW_SD_NR 0
#define ALW_SD_ARCH 4
#define ALW_SD_IP_LO 8
#define ALW_SD_IP_HI 12

#ifndef AUDIT_ARCH_AARCH64
#define AUDIT_ARCH_AARCH64 0xc00000b7U
#endif

/* The trap set (arm64 nrs) == the dispatcher's handled set. Matrix §10
 * Phase 2 item 1 + the user-pinned TASK-058 scope. */
static const long alw_trap_set[] = {
    SYS_openat,     /* 56  — path x1, O_NOFOLLOW parity */
    SYS_openat2,    /* 437 — path x1, open_how.flags O_NOFOLLOW parity */
    SYS_newfstatat, /* 79  — path x1, AT_SYMLINK_NOFOLLOW parity */
    SYS_statx,      /* 291 — path x1, parity; the Bun split-brain trigger */
    SYS_faccessat,  /* 48 */
    SYS_faccessat2, /* 439 — handler remaps to 48 keeping AT_EACCESS */
    SYS_mkdirat,    /* 34 */
    SYS_unlinkat,   /* 35 */
    SYS_renameat,   /* 38  — both paths */
    SYS_renameat2,  /* 276 — both paths + flags */
    SYS_linkat,     /* 37  — both paths */
    SYS_symlinkat,  /* 36  — target + linkpath */
    SYS_fchmodat,   /* 53  — + EPERM->0 (fake_id0 parity) */
    SYS_fchownat,   /* 54  — + EPERM->0 */
    SYS_utimensat,  /* 88  — AT_SYMLINK_NOFOLLOW parity */
    SYS_statfs,     /* 43 */
    SYS_chdir,      /* 49  — + translate-fail fallback parity */
    SYS_truncate,   /* 45 */
    SYS_getcwd,     /* 17  — result forging (reverse translate) */
    SYS_readlinkat, /* 78  — result forging (reverse translate) */
};
#define ALW_TRAP_SET_LEN ((int)(sizeof(alw_trap_set) / sizeof(alw_trap_set[0])))

#define ALW_BPF_MAX_INSNS (2 + 6 * ALW_MAX_BYPASS_RANGES + 1 + ALW_TRAP_SET_LEN + 2)

static int alw_build_filter(struct alw_bpf_insn *insns) {
    int R = g_num_bypass_ranges;
    if (R <= 0 || R > ALW_MAX_BYPASS_RANGES) return -1;
    int n = 0;
    int allow_at = 2 + 6 * R + 1 + ALW_TRAP_SET_LEN;
    int trap_at = allow_at + 1;
    if (allow_at > 255 || trap_at > 255) return -1; /* jt/jf are 8-bit */

    /* [0..1] arch check */
    insns[n].code = ALW_BPF_LD_W_ABS;
    insns[n].jt = 0; insns[n].jf = 0; insns[n].k = ALW_SD_ARCH;
    n++;
    insns[n].code = ALW_BPF_JMP_JEQ_K;
    insns[n].jt = 0; insns[n].jf = (uint8_t)(allow_at - 2);
    insns[n].k = (int32_t)AUDIT_ARCH_AARCH64;
    n++;

    /* IP-range ALLOW bypass blocks */
    for (int i = 0; i < R; i++) {
        int next = 2 + 6 * (i + 1);
        insns[n].code = ALW_BPF_LD_W_ABS;
        insns[n].jt = 0; insns[n].jf = 0; insns[n].k = ALW_SD_IP_HI;
        n++;
        insns[n].code = ALW_BPF_JMP_JEQ_K;
        insns[n].jt = 0; insns[n].jf = (uint8_t)(next - (n + 1));
        insns[n].k = (int32_t)g_bypass_ranges[i].hi32;
        n++;
        insns[n].code = ALW_BPF_LD_W_ABS;
        insns[n].jt = 0; insns[n].jf = 0; insns[n].k = ALW_SD_IP_LO;
        n++;
        insns[n].code = ALW_BPF_JMP_JGE_K;
        insns[n].jt = 0; insns[n].jf = (uint8_t)(next - (n + 1));
        insns[n].k = (int32_t)g_bypass_ranges[i].lo32;
        n++;
        insns[n].code = ALW_BPF_JMP_JGT_K;
        insns[n].jt = (uint8_t)(next - (n + 1)); insns[n].jf = 0;
        insns[n].k = (int32_t)g_bypass_ranges[i].hi32lo;
        n++;
        /* in range: ALLOW */
        insns[n].code = ALW_BPF_RET_A;
        insns[n].jt = 0; insns[n].jf = 0; insns[n].k = (int32_t)SECCOMP_RET_ALLOW;
        n++;
    }

    /* nr trap checks */
    insns[n].code = ALW_BPF_LD_W_ABS;
    insns[n].jt = 0; insns[n].jf = 0; insns[n].k = ALW_SD_NR;
    n++;
    for (int i = 0; i < ALW_TRAP_SET_LEN; i++) {
        insns[n].code = ALW_BPF_JMP_JEQ_K;
        insns[n].jt = (uint8_t)(trap_at - (n + 1)); insns[n].jf = 0;
        insns[n].k = (int32_t)alw_trap_set[i];
        n++;
    }

    /* not trapped, not bypassed -> ALLOW */
    insns[n].code = ALW_BPF_RET_A;
    insns[n].jt = 0; insns[n].jf = 0; insns[n].k = (int32_t)SECCOMP_RET_ALLOW;
    n++;
    /* trapped -> SIGSYS with the magic in the data bits */
    insns[n].code = ALW_BPF_RET_A;
    insns[n].jt = 0; insns[n].jf = 0;
    insns[n].k = (int32_t)(SECCOMP_RET_TRAP | VFS_TRAP_MAGIC);
    n++;

    if (n != trap_at + 1) return -1; /* layout invariant */
    return n;
}

/* ============================================================================
 * Install (constructor, env-gated)
 * ============================================================================ */

/* Best-effort one-line warning to the guest /tmp (VFS-translated), raw
 * syscalls only; silent no-op when /tmp is unavailable. Constructor
 * context — the converting raw_syscall6/snprintf are fine here (this is
 * NOT the signal handler). */
static void vfs_seccomp_warn(const char *msg) {
    char tbuf[PATH_MAX];
    const char *tp = translate_path("/tmp/alw_seccomp.log", tbuf, sizeof(tbuf));
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)tp,
                               O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644, 0, 0);
    if (fd < 0) return;
    char line[160];
    int n = snprintf(line, sizeof(line), "pid=%d TASK-058 seccomp: %s\n",
                     (int)getpid(), msg);
    if (n > 0) {
        ssize_t w = raw_syscall6(SYS_write, fd, (long)line, (long)n, 0, 0, 0);
        (void)w;
    }
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
}

__attribute__((constructor(102)))
static void vfs_seccomp_init(void) {
#ifdef ALW_SECCOMP_DEBUG
    g_seccomp_dbg = getenv("ALW_LD_FAST_SECCOMP_DEBUG") != NULL;
#endif
    const char *e = getenv("ALW_LD_FAST_SECCOMP");
    if (!e || strcmp(e, "1") != 0) return;

    if (!g_initialized) vfs_preload_init();

    struct alw_phdr_ctx ctx;
    ctx.anchor = (const void *)&vfs_raw_syscall6;
    dl_iterate_phdr(alw_collect_ranges_cb, &ctx);

    /* The preload range is MANDATORY: without it the handler's own raw
     * syscalls would re-trap (infinite recursion). libc/ld ranges are
     * best-effort. */
    if (!g_preload_range_found) {
        vfs_seccomp_warn("preload PT_LOAD range not found; filter NOT installed");
        return;
    }
    if (g_num_bypass_ranges == 0) {
        vfs_seccomp_warn("no bypass ranges; filter NOT installed");
        return;
    }

    static struct alw_bpf_insn insns[ALW_BPF_MAX_INSNS];
    int len = alw_build_filter(insns);
    if (len <= 0) {
        vfs_seccomp_warn("filter build failed; NOT installed");
        return;
    }
    static struct alw_bpf_prog prog;
    prog.len = (uint16_t)len;
    prog.insns = insns;

    /* Raw prctl/seccomp — the TASK-057 PLT hooks fake both; the filter
     * install must reach the real kernel. */
    long nnp = vfs_raw_syscall6(SYS_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0, 0);
    if (nnp != 0) {
        vfs_seccomp_warn("prctl(PR_SET_NO_NEW_PRIVS) failed; filter NOT installed");
        return;
    }
    long rc = vfs_raw_syscall6(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0,
                               (long)&prog, 0, 0, 0);
    if (rc != 0) {
        vfs_seccomp_warn("seccomp(SET_MODE_FILTER) failed; filter NOT installed");
        return;
    }
    g_vfs_seccomp_active = true;
}

/* ============================================================================
 * Async-signal-safe translation helpers (mount table is static post-init;
 * hand-rolled bounded string ops — no snprintf/malloc/stdio)
 * ============================================================================ */

static size_t alw_sc_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/* mirror of translate_path() — absolute paths only; passthrough mounts and
 * non-matching paths return unchanged; default = rootfs prefix. */
static const char *seccomp_translate(const char *path, char *buf, size_t bufsz) {
    if (!path || path[0] != '/' || g_profile_root_len == 0) return path;
    if (prefix_match(path, g_profile_root, g_profile_root_len)) return path;
    if (g_fakefs_root[0] && prefix_match(path, g_fakefs_root, strlen(g_fakefs_root)))
        return path;
    for (size_t i = 0; i < g_num_mounts; i++) {
        const mount_entry_t *m = &g_mounts[i];
        if (!prefix_match(path, m->guest_prefix, m->guest_len)) continue;
        if (m->kind == MOUNT_PASSTHROUGH) return path;
        size_t rlen = alw_sc_strlen(path + m->guest_len);
        if (m->host_len + rlen + 1 > bufsz) return path;
        memcpy(buf, m->host_prefix, m->host_len);
        memcpy(buf + m->host_len, path + m->guest_len, rlen + 1);
        return buf;
    }
    size_t plen = alw_sc_strlen(path);
    if (path[1] == '\0') { /* "/" -> rootfs itself (translate_path parity) */
        if (g_profile_root_len + 1 > bufsz) return path;
        memcpy(buf, g_profile_root, g_profile_root_len + 1);
        return buf;
    }
    if (g_profile_root_len + plen + 1 > bufsz) return path;
    memcpy(buf, g_profile_root, g_profile_root_len);
    memcpy(buf + g_profile_root_len, path, plen + 1);
    return buf;
}

/* async-safe mirror of resolve_host_symlink() (bounded hops, raw syscalls) */
static void seccomp_resolve_host_symlink(const char *host_path, char *out, size_t outsz) {
    char cur[PATH_MAX];
    size_t curlen = alw_sc_strlen(host_path);
    if (curlen + 1 > sizeof(cur)) curlen = sizeof(cur) - 1;
    memcpy(cur, host_path, curlen);
    cur[curlen] = '\0';
    for (int hop = 0; hop < 16; hop++) {
        char link_target[PATH_MAX];
        long n = vfs_raw_syscall6(SYS_readlinkat, AT_FDCWD, (long)cur,
                                  (long)link_target, (long)(sizeof(link_target) - 1), 0, 0);
        if (n <= 0) break;
        size_t tlen = (size_t)n;
        if (tlen >= sizeof(link_target)) tlen = sizeof(link_target) - 1;
        link_target[tlen] = '\0';
        if (link_target[0] == '/') {
            char tbuf[PATH_MAX];
            const char *translated = seccomp_translate(link_target, tbuf, sizeof(tbuf));
            size_t vlen = alw_sc_strlen(translated);
            if (vlen + 1 > sizeof(cur)) break;
            memcpy(cur, translated, vlen + 1);
        } else {
            const char *slash = strrchr(cur, '/');
            if (!slash) break;
            size_t dlen = (size_t)(slash - cur);
            if (dlen + 1 + tlen + 1 > sizeof(cur)) break;
            memmove(cur + dlen + 1, link_target, tlen + 1);
            cur[dlen] = '/';
        }
    }
    size_t olen = alw_sc_strlen(cur);
    if (olen + 1 > outsz) olen = outsz - 1;
    memcpy(out, cur, olen);
    out[olen] = '\0';
}

/* mirror of translate_path_follow() */
static const char *seccomp_translate_follow(const char *path, char *buf, size_t bufsz) {
    char raw[PATH_MAX];
    const char *r = seccomp_translate(path, raw, sizeof(raw));
    if (!r || r[0] != '/' || g_profile_root_len == 0) return r;
    bool in_vfs = prefix_match(r, g_profile_root, g_profile_root_len) ||
                  (g_fakefs_root[0] && prefix_match(r, g_fakefs_root, strlen(g_fakefs_root)));
    if (!in_vfs) return r;
    seccomp_resolve_host_symlink(r, buf, bufsz);
    return buf;
}

/* mirror of reverse_translate_path() incl. the /data/data <-> /data/user/0
 * alternate spellings (TASK-054). No match -> copy unchanged. */
static void seccomp_strip_rest(const char *rest, char *out, size_t outsz) {
    if (!rest[0]) {
        if (outsz >= 2) { out[0] = '/'; out[1] = '\0'; }
        else if (outsz >= 1) out[0] = '\0';
        return;
    }
    size_t rlen = alw_sc_strlen(rest);
    if (rlen + 1 > outsz) rlen = outsz - 1;
    memcpy(out, rest, rlen);
    out[rlen] = '\0';
}

static void seccomp_reverse(const char *host_path, char *out, size_t outsz) {
    if (g_profile_root_len > 0 &&
        prefix_match(host_path, g_profile_root, g_profile_root_len)) {
        seccomp_strip_rest(host_path + g_profile_root_len, out, outsz);
        return;
    }
    if (g_fakefs_root[0]) {
        size_t flen = strlen(g_fakefs_root);
        if (prefix_match(host_path, g_fakefs_root, flen)) {
            seccomp_strip_rest(host_path + flen, out, outsz);
            return;
        }
    }
    if (g_profile_root_alt[0] &&
        prefix_match(host_path, g_profile_root_alt, strlen(g_profile_root_alt))) {
        seccomp_strip_rest(host_path + strlen(g_profile_root_alt), out, outsz);
        return;
    }
    if (g_fakefs_root_alt[0] &&
        prefix_match(host_path, g_fakefs_root_alt, strlen(g_fakefs_root_alt))) {
        seccomp_strip_rest(host_path + strlen(g_fakefs_root_alt), out, outsz);
        return;
    }
    seccomp_strip_rest(host_path, out, outsz); /* no match: unchanged */
}

/* ============================================================================
 * SIGSYS dispatcher (async-signal-safe)
 * ============================================================================ */

/* Defensive re-entrancy guard: the filter's IP bypass should make
 * self-traps impossible; if one ever lands here, forge -ENOSYS instead of
 * recursing into the stack. */
static __thread bool g_in_seccomp_dispatch = false;

void vfs_seccomp_dispatch(siginfo_t *info, ucontext_t *uc) {
    (void)info;
    unsigned long long *regs = uc->uc_mcontext.regs;
    if (g_in_seccomp_dispatch) {
        regs[0] = (unsigned long long)(-ENOSYS);
        return;
    }
    g_in_seccomp_dispatch = true;

    /* arm64 syscall ABI: x8 = nr, x0-x5 = args */
    long nr = (long)regs[8];
    long a0 = (long)regs[0];
    long a1 = (long)regs[1];
    long a2 = (long)regs[2];
    long a3 = (long)regs[3];
    long a4 = (long)regs[4];
    long a5 = (long)regs[5];
    long ret;
    char buf[PATH_MAX];
#ifdef ALW_SECCOMP_DEBUG
    if (g_seccomp_dbg)
        seccomp_dbg_log("DISP-IN nr pc r0", (unsigned long)nr,
                        (unsigned long)uc->uc_mcontext.pc, (unsigned long)a0);
#endif

    switch (nr) {
    /* ---- Mode 1: path translation ---- */
    case SYS_openat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a2 & O_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_openat2: {
        const char *p = (const char *)a1;
        /* the caller's open_how struct is passed through unmutated — the
         * kernel dereferences it at exec time */
        const struct open_how *how = (const struct open_how *)a2;
        bool nofollow = how && (how->flags & O_NOFOLLOW);
        const char *tp = (p && p[0] == '/')
                             ? (nofollow ? seccomp_translate(p, buf, sizeof(buf))
                                         : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_newfstatat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a3 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_statx: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a2 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_faccessat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a3 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_faccessat2: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a3 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        /* aarch64 has no faccessat2 syscall (439); remap to faccessat(48)
         * keeping only AT_EACCESS — mirrors the syscall() dispatcher
         * (vfs_exec_syscall.c). */
        ret = vfs_raw_syscall6(SYS_faccessat, a0, (long)tp, a2,
                               (long)((int)a3 & AT_EACCESS), 0, 0);
        break;
    }
    case SYS_mkdirat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_unlinkat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_renameat: {
        const char *oldp = (const char *)a1;
        const char *newp = (const char *)a3;
        const char *told = (oldp && oldp[0] == '/') ? seccomp_translate(oldp, buf, sizeof(buf)) : oldp;
        char buf2[PATH_MAX];
        const char *tnew = (newp && newp[0] == '/') ? seccomp_translate(newp, buf2, sizeof(buf2)) : newp;
        ret = vfs_raw_syscall6(nr, a0, (long)told, a2, (long)tnew, 0, 0);
        break;
    }
    case SYS_renameat2: {
        const char *oldp = (const char *)a1;
        const char *newp = (const char *)a3;
        const char *told = (oldp && oldp[0] == '/') ? seccomp_translate(oldp, buf, sizeof(buf)) : oldp;
        char buf2[PATH_MAX];
        const char *tnew = (newp && newp[0] == '/') ? seccomp_translate(newp, buf2, sizeof(buf2)) : newp;
        ret = vfs_raw_syscall6(nr, a0, (long)told, a2, (long)tnew, a4, a5);
        break;
    }
    case SYS_linkat: {
        /* PLT-hook parity (vfs_fs_stat.c linkat): oldpath follows
         * AT_SYMLINK_FOLLOW, newpath plain, flags pass through. */
        const char *oldp = (const char *)a1;
        const char *newp = (const char *)a3;
        const char *told = (oldp && oldp[0] == '/')
                               ? (((int)a4 & AT_SYMLINK_FOLLOW)
                                      ? seccomp_translate_follow(oldp, buf, sizeof(buf))
                                      : seccomp_translate(oldp, buf, sizeof(buf)))
                               : oldp;
        char buf2[PATH_MAX];
        const char *tnew = (newp && newp[0] == '/') ? seccomp_translate(newp, buf2, sizeof(buf2)) : newp;
        ret = vfs_raw_syscall6(nr, a0, (long)told, a2, (long)tnew, a4, a5);
        break;
    }
    case SYS_symlinkat: {
        /* symlinkat(target, newdirfd, linkpath): target=a0, linkpath=a2.
         * PLT-hook parity (vfs_fs_stat.c symlinkat): ONLY the linkpath
         * translates — the target is stored verbatim in the symlink (the
         * guest's own target string must survive readlink intact). */
        const char *lp = (const char *)a2;
        char buf2[PATH_MAX];
        const char *tlp = (lp && lp[0] == '/') ? seccomp_translate(lp, buf2, sizeof(buf2)) : lp;
        ret = vfs_raw_syscall6(nr, a0, a1, (long)tlp, a3, a4, a5);
        break;
    }
    case SYS_fchmodat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a3 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        /* Mode 3 (fake_id0 parity): EPERM -> success */
        if (ret == (long)-EPERM) ret = 0;
        break;
    }
    case SYS_fchownat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        /* Mode 3 (fake_id0 parity): EPERM -> success */
        if (ret == (long)-EPERM) ret = 0;
        break;
    }
    case SYS_utimensat: {
        const char *p = (const char *)a1;
        const char *tp = (p && p[0] == '/')
                             ? (((int)a3 & AT_SYMLINK_NOFOLLOW)
                                    ? seccomp_translate(p, buf, sizeof(buf))
                                    : seccomp_translate_follow(p, buf, sizeof(buf)))
                             : p;
        ret = vfs_raw_syscall6(nr, a0, (long)tp, a2, a3, a4, a5);
        break;
    }
    case SYS_statfs: {
        const char *p = (const char *)a0;
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        ret = vfs_raw_syscall6(nr, (long)tp, a1, a2, a3, a4, a5);
        break;
    }
    case SYS_chdir: {
        const char *p = (const char *)a0;
        const char *tp = seccomp_translate(p, buf, sizeof(buf));
        ret = vfs_raw_syscall6(SYS_chdir, (long)tp, 0, 0, 0, 0, 0);
        /* PLT-hook parity (vfs_fs_stat.c chdir): host-absolute dirs
         * outside the sysroot must not be rootfs-prefixed — retry with
         * the original path on failure. */
        if (ret != 0 && tp != p && p && p[0] == '/') {
            ret = vfs_raw_syscall6(SYS_chdir, a0, 0, 0, 0, 0, 0);
        }
        break;
    }
    case SYS_truncate: {
        const char *p = (const char *)a0;
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        ret = vfs_raw_syscall6(nr, (long)tp, a1, a2, a3, a4, a5);
        break;
    }

    /* ---- Mode 2: result forging ---- */
    case SYS_getcwd: {
        char *ubuf = (char *)a0;
        size_t sz = (size_t)a1;
        if (!ubuf || sz == 0) {
            ret = -EINVAL;
            break;
        }
        char local[PATH_MAX];
        ret = vfs_raw_syscall6(SYS_getcwd, (long)local, (long)sizeof(local), 0, 0, 0, 0);
        if (ret > 0 && (size_t)ret < sizeof(local)) {
            local[ret] = '\0';
            char vbuf[PATH_MAX];
            seccomp_reverse(local, vbuf, sizeof(vbuf));
            size_t vlen = alw_sc_strlen(vbuf);
            if (vlen + 1 <= sz) {
                memcpy(ubuf, vbuf, vlen + 1);
                ret = (long)vlen;
            } else {
                ret = -ERANGE;
            }
        }
        break;
    }
    case SYS_readlinkat: {
        const char *p = (const char *)a1;
        char *ubuf = (char *)a2;
        size_t bufsz = (size_t)a3;
        if (!ubuf || bufsz == 0) {
            ret = ubuf ? 0 : (long)-EINVAL;
            break;
        }
        const char *tp = (p && p[0] == '/') ? seccomp_translate(p, buf, sizeof(buf)) : p;
        /* stack-buffer cap: bufsiz > PATH_MAX is clamped (no heap in a
         * signal handler); readlink callers never use such sizes in
         * practice. */
        char local[PATH_MAX];
        size_t lsz = bufsz < sizeof(local) ? bufsz : sizeof(local);
        ret = vfs_raw_syscall6(SYS_readlinkat, a0, (long)tp, (long)local, (long)lsz, 0, 0);
        if (ret > 0) {
            size_t n = (size_t)ret;
            if (n >= sizeof(local)) n = sizeof(local) - 1;
            local[n] = '\0';
            /* reverse host-rootfs targets (covers /proc/{self,<pid>}/{fd,cwd}
             * results — they resolve to host paths); no-match copies
             * unchanged. Mirrors the TASK-057 PLT/dispatcher hooks. */
            char vbuf[PATH_MAX];
            seccomp_reverse(local, vbuf, sizeof(vbuf));
            size_t vlen = alw_sc_strlen(vbuf);
            if (vlen <= n) {
                memcpy(ubuf, vbuf, vlen);
                ret = (long)vlen;
            }
            /* else: keep the raw (truncated) result — honest */
        }
        break;
    }

    default:
        /* trap set == handler set by construction; defensive pass-through */
        ret = vfs_raw_syscall6(nr, a0, a1, a2, a3, a4, a5);
        break;
    }

    regs[0] = (unsigned long long)ret;
#ifdef ALW_SECCOMP_DEBUG
    if (g_seccomp_dbg)
        seccomp_dbg_log("DISP-OUT ret oldpc", (unsigned long)ret,
                        (unsigned long)uc->uc_mcontext.pc, 0);
#endif
    /* NO pc adjustment: on-device measurement (kernel 6.6.118, TASK-058
     * Probe B marker test) proves the seccomp RET_TRAP signal frame's PC
     * already points PAST the trapped SVC (saved pc == post-svc address),
     * so sigreturn resumes at the next instruction by itself. Advancing
     * pc here skips an extra instruction (layout-dependent SIGSEGV/garbage
     * returns — observed and fixed). */
    g_in_seccomp_dispatch = false;
}

#else /* !__aarch64__ */

void vfs_seccomp_dispatch(siginfo_t *info, ucontext_t *uc) {
    (void)info;
    (void)uc;
}

#endif /* __aarch64__ */
