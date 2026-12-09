#include "vfs_internal.h"

/* ============================================================================
 * Static Binary Fallback Router (execve / posix_spawn / posix_spawnp)
 * ============================================================================ */

typedef enum {
    EXEC_KIND_ERROR = 0,
    EXEC_KIND_DYNAMIC_ELF,
    EXEC_KIND_STATIC_ELF,
    EXEC_KIND_SHEBANG
} exec_kind_t;

/* TASK-059: Bun-class basenames — the raw inline `svc #0` callers the Phase 2
 * seccomp trap exists for (matrix §8/§10; TASK-055 addendum split-brain). */
static bool alw_is_bun_class_name(const char *path) {
    if (!path) return false;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return strcmp(base, "opencode") == 0 || strcmp(base, "bun") == 0 ||
           strcmp(base, "bunx") == 0;
}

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
        /* TASK-059: the former forced EXEC_KIND_STATIC_ELF for the Bun class
         * (opencode/bun/bunx -> static_proot) is removed. Phase 2's seccomp
         * RET_TRAP trap translates their inline svc #0 syscalls natively
         * (route_exec auto-enables ALW_LD_FAST_SECCOMP for the class), so
         * the class takes the standard native loader branch. Device-verified
         * precondition (2026-12-09): /usr/bin/opencode (218 MB) is ET_EXEC
         * WITH PT_INTERP -> natural EXEC_KIND_DYNAMIC_ELF classification.
         * The static_proot branch itself stays for genuinely static ELFs. */
        return has_pt_interp ? EXEC_KIND_DYNAMIC_ELF : EXEC_KIND_STATIC_ELF;
    }

    close(fd);
    return EXEC_KIND_ERROR;
}

/* TASK-050 AC-01: env-gated exec routing audit trace (ALW_EXEC_TRACE=1).
 * Logs every route_exec decision to the guest /tmp (VFS-translated) so
 * hook/scriptlet subprocess routing can be audited on-device. The static
 * check caches getenv() once; zero cost when the variable is unset. */
static void alw_exec_trace(const char *pathname, exec_kind_t kind, const char *host_target,
                           const char *branch, char *const *argv) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("ALW_EXEC_TRACE");
        enabled = (e && e[0] && strcmp(e, "0") != 0) ? 1 : 0;
    }
    if (!enabled) return;
    char tbuf[PATH_MAX];
    const char *tp = translate_path("/tmp/alw_exec_trace.log", tbuf, sizeof(tbuf));
    int fd = (int)raw_syscall6(SYS_openat, AT_FDCWD, (long)tp,
                               O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644, 0, 0);
    if (fd < 0) return;
    char line[PATH_MAX * 3];
    int n = snprintf(line, sizeof(line),
                     "pid=%d path=%s kind=%d target=%s branch=%s argv0=%s\n",
                     (int)getpid(), pathname ? pathname : "(null)", (int)kind,
                     host_target ? host_target : "(null)", branch ? branch : "(null)",
                     (argv && argv[0]) ? argv[0] : "(null)");
    if (n > 0) {
        ssize_t w = raw_syscall6(SYS_write, fd, (long)line, (long)n, 0, 0, 0);
        (void)w;
    }
    raw_syscall6(SYS_close, fd, 0, 0, 0, 0, 0);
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

/* TASK-050 AC-01: true when `p` points inside the guest rootfs, accepting
 * both /data/data/... and /data/user/0/... spellings (the app dir is the
 * same tree; LdFastRunner, the harness and the session disagree on which
 * spelling they export). Mirrors the chroot() normalization in
 * vfs_fs_stat.c. */
static bool alw_path_in_profile_root(const char *p) {
    if (!g_profile_root[0] || !p || p[0] != '/') return false;
    if (prefix_match(p, g_profile_root, g_profile_root_len)) return true;
    char alt[PATH_MAX];
    int n;
    if (strncmp(p, "/data/data", 10) == 0) {
        n = snprintf(alt, sizeof(alt), "/data/user/0%s", p + 10);
    } else if (strncmp(p, "/data/user/0", 12) == 0) {
        n = snprintf(alt, sizeof(alt), "/data/data%s", p + 12);
    } else {
        return false;
    }
    if (n <= 0 || (size_t)n >= sizeof(alt)) return false;
    return prefix_match(alt, g_profile_root, g_profile_root_len);
}

/* TASK-050 AC-01: strip every guest-rootfs entry from an LD_PRELOAD value.
 * The static-proot fallback spawns Android's lib_proot.so, a bionic binary
 * linked by /system/bin/linker64. Bionic children must not inherit guest
 * glibc preload libraries: libtva_drm_shim_wayland.so (global LD_PRELOAD
 * since TASK-048) needs libxcb.so.1, which bionic cannot resolve because
 * the guest LD_LIBRARY_PATH is deliberately dropped for it (guest libc.so
 * is a GNU ld script and poisons bionic otherwise). The child then dies
 * with "CANNOT LINK EXECUTABLE ...: library libxcb.so.1 not found" and
 * pacman reports "command failed to execute correctly" after every
 * transaction, because ldconfig is a static-pie guest binary and always
 * takes this route. Host-side preload entries are kept. */
static void strip_guest_preload(const char *val, char *out, size_t outsz) {
    out[0] = '\0';
    if (!val || !val[0]) return;
    char *copy = strdup(val);
    if (!copy) return;
    char *save = NULL;
    size_t pos = 0;
    for (char *tok = strtok_r(copy, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        if (strstr(tok, "libvfs_preload.so") != NULL) continue;
        if (alw_path_in_profile_root(tok)) continue;
        int n = snprintf(out + pos, outsz - pos, "%s%s", pos > 0 ? ":" : "", tok);
        if (n < 0 || (size_t)n >= outsz - pos) break;
        pos += (size_t)n;
    }
    free(copy);
}

static char **build_env_for_exec(char *const envp[], const char *virtual_exe,
                                 bool strip_preload, bool bun_class) {
    size_t count = 0;
    if (envp) {
        while (envp[count]) count++;
    }

    char **new_env = calloc(count + 16, sizeof(char *));
    if (!new_env) return NULL;

    bool has_preload = false, has_root = false, has_fakefs = false;
    bool has_rt = false, has_ld = false, has_proot = false;
    bool has_libpath = false, has_seccomp = false;

    size_t out = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(envp[i], "ALW_LD_FAST_EXE=", 16) == 0) continue;
        if (strncmp(envp[i], "LD_PRELOAD=", 11) == 0) {
            if (strip_preload) {
                char cleaned[PATH_MAX];
                strip_guest_preload(envp[i] + 11, cleaned, sizeof(cleaned));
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
        else if (strncmp(envp[i], "ALW_LD_FAST_SECCOMP=", 21) == 0) has_seccomp = true;
        else if (strncmp(envp[i], "LD_LIBRARY_PATH=", 16) == 0) {
            has_libpath = true;
            if (strip_preload) {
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
        }
        new_env[out++] = strdup(envp[i]);
    }

    char tmp[PATH_MAX + 32];
    if (!strip_preload && !has_preload && g_preload_path[0]) {
        snprintf(tmp, sizeof(tmp), "LD_PRELOAD=%s", g_preload_path);
        new_env[out++] = strdup(tmp);
    }
    /* TASK-050 AC-01: preserve the guest library search path in the child
     * envp. pacman/libalpm scriptlet + hook subprocesses are spawned with a
     * stripped or custom envp; the loader argv already carries
     * --library-path <g_libpath>, but glibc tools and dlopen() callers read
     * LD_LIBRARY_PATH from the environment, so re-export the cached guest
     * path when the parent envp dropped it. Never re-added on the bionic
     * static-proot route (see above). */
    if (!strip_preload && !has_libpath && g_libpath[0]) {
        snprintf(tmp, sizeof(tmp), "LD_LIBRARY_PATH=%s", g_libpath);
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
    /* TASK-059: Bun-class auto-enable of the Phase 2 seccomp trap — fills
     * the UNSET case only; an explicit caller value (incl. =0) always wins
     * (the gate in vfs_seccomp.c is strict strcmp(e,"1")). Not injected on
     * the static-proot route: that child is bionic lib_proot.so (VFS preload
     * stripped) and proot translates via ptrace anyway. */
    if (bun_class && !strip_preload && !has_seccomp) {
        new_env[out++] = strdup("ALW_LD_FAST_SECCOMP=1");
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
    alw_exec_trace(pathname, kind, host_target, "inspect", argv);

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

    /* TASK-050 AC-01: usrmerge guard. pacman scriptlet/hook subprocesses exec
     * classic guest system paths (/bin/sh, /sbin/*). On a guest rootfs whose
     * /bin symlink is missing those translate to nonexistent host paths and
     * the direct-exec fallthrough could reach Android's Bionic /system/bin/sh
     * (wrong libc, wrong everything). Retry the same exec under the guest
     * /usr/bin/<tool> instead; the recursion cannot re-enter this guard
     * because the rewritten path starts with /usr/. */
    if (kind == EXEC_KIND_ERROR && g_profile_root[0] && effective_path &&
        (strncmp(effective_path, "/bin/", 5) == 0 ||
         strncmp(effective_path, "/sbin/", 6) == 0)) {
        const char *base = strrchr(effective_path, '/');
        if (base && base[1]) {
            char alt[PATH_MAX];
            int n = snprintf(alt, sizeof(alt), "/usr/bin/%s", base + 1);
            if (n > 0 && (size_t)n < sizeof(alt)) {
                alw_exec_trace(effective_path, kind, host_target, "usrmerge_retry", argv);
                return route_exec(alt, argv, envp, use_spawn, pid_out, fa, attr);
            }
        }
    }

    bool is_static_proot = (kind == EXEC_KIND_STATIC_ELF && g_proot_path[0]);
    /* TASK-059: Bun-class targets auto-enable the Phase 2 seccomp trap (see
     * build_env_for_exec). A statically-linked Bun binary (no PT_INTERP)
     * keeps the proot route — proot translates via ptrace, the trap adds
     * nothing there. */
    bool bun_class = alw_is_bun_class_name(effective_path) && !is_static_proot;
    char **new_env = build_env_for_exec(envp, virtual_buf, is_static_proot, bun_class);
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

        alw_exec_trace(pathname, kind, host_target, "loader", new_argv);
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

        alw_exec_trace(pathname, kind, host_target, "static_proot", new_argv);
        if (use_spawn) {
            rc = real_posix_spawn(pid_out, g_proot_path, fa, attr, new_argv, new_env);
        } else {
            rc = real_execve(g_proot_path, new_argv, new_env);
        }
        free(new_argv);
    } else {
        alw_exec_trace(pathname, kind, host_target, "direct", argv);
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
#if defined(__aarch64__)
            /* aarch64 has no faccessat2 syscall (439); Android seccomp blocks
             * it. Remap to faccessat(48) keeping only AT_EACCESS. */
            if (number == SYS_faccessat2) {
                return real_syscall(SYS_faccessat, a1, tp, a3, ((int)a4 & AT_EACCESS), a5, a6);
            }
#endif
            return real_syscall(number, a1, tp, a3, a4, a5, a6);
        }
        case SYS_readlinkat: {
            const char *p = (const char *)a2;
            if (is_proc_self_exe(p)) {
                return (long)handle_proc_self_exe((int)a1, p, (char *)a3, (size_t)a4);
            }
            const char *tp = (p && p[0] == '/') ? translate_path(p, buf, sizeof(buf)) : p;
            long n = real_syscall(number, a1, tp, a3, a4, a5, a6);
            /* TASK-057: /proc/{self,<pid>}/{fd/<n>,cwd} targets resolve to host
             * paths; reverse-translate so the app-data prefix never leaks
             * (mirrors the PLT readlinkat hook in vfs_fs_stat.c). */
            if (n > 0 && is_proc_fd_or_cwd_path(p)) {
                char tmp[PATH_MAX + 1];
                if ((size_t)n < sizeof(tmp)) {
                    memcpy(tmp, (char *)a3, (size_t)n);
                    tmp[n] = '\0';
                    char vpath[PATH_MAX];
                    reverse_translate_path(tmp, vpath, sizeof(vpath));
                    size_t vlen = strlen(vpath);
                    if (vlen <= (size_t)n) {
                        memcpy((char *)a3, vpath, vlen);
                        return (long)vlen;
                    }
                }
            }
            return n;
        }
#ifdef __aarch64__
        /* TASK-057: arm64 kernel clone ABI (CONFIG_CLONE_BACKWARDS, generic
         * wrapper in kernel/fork.c): (flags, newsp, parent_tid, tls,
         * child_tid) — flags is arg0. Mask the namespace flags before the
         * kernel sees them (libnosandbox.c semantics). x86_64 passes fn to
         * the kernel instead — this .so ships aarch64-only, hence the guard. */
        case SYS_clone: {
            int masked = ((int)a1) & ~ALW_CLONE_NEW_MASK;
            if (masked != (int)a1) a1 = masked;
            return real_syscall(number, a1, a2, a3, a4, a5, a6);
        }
#endif
        case SYS_clone3: {
            /* struct clone_args.flags is the first __aligned_u64 member
             * (uapi-stable, versioned by size). Mask on a private copy —
             * never mutate the caller's struct. glibc exports no clone3
             * wrapper, so this dispatcher case is the effective coverage. */
            __attribute__((aligned(8))) unsigned char local[256];
            if (a1 && (size_t)a2 <= sizeof(local)) {
                memcpy(local, (const void *)a1, (size_t)a2);
                uint64_t *flagsp = (uint64_t *)local;
                uint64_t keep = (uint64_t)(~(uint32_t)ALW_CLONE_NEW_MASK);
                uint64_t masked = *flagsp & keep;
                if (masked != *flagsp) {
                    *flagsp = masked;
                    return real_syscall(number, (long)local, a2, a3, a4, a5, a6);
                }
            }
            return real_syscall(number, a1, a2, a3, a4, a5, a6);
        }
        case SYS_capset: {
            long rc = real_syscall(number, a1, a2, a3, a4, a5, a6);
            /* fake_id0 parity (matrix §12.3): EPERM -> success. */
            if (rc == -1 && errno == EPERM) return 0;
            return rc;
        }
        case SYS_seccomp: {
            /* TASK-057: fake-success for the SET modes (see the PLT seccomp
             * hook in vfs_net_dns.c for the rationale). */
            if ((unsigned int)a1 == SECCOMP_SET_MODE_STRICT ||
                (unsigned int)a1 == SECCOMP_SET_MODE_FILTER) {
                return 0;
            }
            return real_syscall(number, a1, a2, a3, a4, a5, a6);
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

