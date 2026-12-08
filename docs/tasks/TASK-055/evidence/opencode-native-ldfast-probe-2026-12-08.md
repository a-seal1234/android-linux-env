# TASK-055 addendum — native-LD_FAST `opencode` probes + hybrid follow-up note (2026-12-08)

**Status impact: none.** TASK-055 verdict stays **NO-GO / closed**. This is a user-directed
read-only diagnosis (no APK install/reinstall, no repo source changes) run after the spike,
plus the user-mandated follow-up note below.

## 0. Follow-up note (user-directed, 2026-12-08)

**Hybrid idea recorded for later:** borrow chroot-ng's *selective* `SECCOMP_RET_TRAP` →
`SIGSYS` translation technique **inside `libvfs_preload`** (without adopting chroot-ng) as the
candidate fix for LD_FAST's raw-inline-syscall gap on Bun-class binaries. The spike already
proved the mechanism works on this device (seccomp install + `RET_ERRNO` filter pass under
`run-as`; `RET_TRAP`→SIGSYS tier verified by chroot-ng upstream on Android 15 + ALW's own
LD_FAST SIGSYS precedent in the real `untrusted_app` domain). See §3 for why this is now the
only viable fix path.

## 1. Where/why `opencode` is routed to PRoot fallback (source analysis)

`core/proot/native/ld_fast/vfs_exec_syscall.c`:

- `inspect_executable()` (:47–77): `/usr/bin/opencode` is **ET_EXEC (non-PIE) *with*
  PT_INTERP = `/lib/ld-linux-aarch64.so.1`** (guest glibc loader; absent on Android).
  For ELFs with PT_INTERP the basename check at **:73** (`opencode`/`bun`/`bunx`) forces
  `EXEC_KIND_STATIC_ELF` — comment (:69–70): *"Bun/Zig single-file binaries (e.g. opencode)
  issue inline svc #0 statx/openat syscalls that bypass LD_PRELOAD; route via PRoot."*
  (Without the name check it would classify as `EXEC_KIND_DYNAMIC_ELF`.)
- `route_exec()` :420 `is_static_proot = (kind == EXEC_KIND_STATIC_ELF && g_proot_path[0])`
  → :467–517 spawns `lib_proot.so -0 -r <rootfs> -b /proc -b /dev -b /sys` + FakeFS binds
  (`shm`, `tmp`, `var/tmp`, `run`, `resolv.conf`, `hosts`, runtime dirs), stripping guest
  `LD_PRELOAD`/`LD_LIBRARY_PATH` for the bionic proot child.

On-device routing proof (`ALW_EXEC_TRACE=1`, `fakefs/tmp/alw_exec_trace.log`):

```
pid=12237 path=/usr/bin/opencode kind=2 target=<rootfs>/usr/bin/opencode branch=inspect argv0=opencode
pid=12237 path=/usr/bin/opencode kind=2 target=<rootfs>/usr/bin/opencode branch=static_proot argv0=<apk>/lib/arm64/lib_proot.so
```

## 2. Probe matrix (all native = loader-direct via `lib_ld_fast.so`, bypassing `route_exec`)

Harness note: a nested loader invocation from a VFS-preloaded guest bash is **not** a valid
bypass — `route_exec`'s `/proc/self/exe` redirect (:357–364) rewrites `pathname == g_ld_path`
to `ALW_LD_FAST_EXE` (observed: bash received `--library-path` as its own argv → bash usage
dump). Probes therefore exec the loader directly from a non-preloaded parent
(temp script `files/t55_ldnative_probe.sh`, env shape = `t50_probe.sh`; removed in cleanup).

| # | Condition | Result |
|---|---|---|
| A | standard harness (bash → route_exec → **proot fallback**), `opencode --version` | ✅ **RC=0**, `opencode v2.1.4`; `opencode.log`: `"cli starting" version=2.1.4` |
| A2 | **native loader-direct**, default env (HOME=/home/alw) | ❌ RC=1, `PlatformError: AlreadyExists` (trace §2a) |
| B1 | native, `HOME` unset | ❌ identical to A2 (opencode resolves home via getpwuid, not `$HOME`) |
| B2 | native, **fresh `TMPDIR=/tmp/oc_test`** (pre-created) | ❌ identical to A2 — TMPDIR does not redirect the data dir |
| B3 | native, `HOME=<host abs path under filesDir>` | ❌ identical — `$HOME` ignored for dir resolution |
| B4 | native, `XDG_DATA_HOME=<host abs>` + `TMPDIR=<host abs>` | ❌ identical — XDG_DATA_HOME ignored |
| S | native, `opencode serve` (15 s bound) | ❌ identical to A2 (same init order) |

### 2a. Exact captured trace (A2/B1/B2/B3/B4/S — byte-identical)

```
PlatformError: AlreadyExists: FileSystem.makeDirectory (/home/alw/.local/share/opencode/log)
    at Fp (/$bunfs/root/chunk-3k296rgr.js:2:1151)
    at <anonymous> (/$bunfs/root/chunk-1v2383w9.js:20:5558)
    at guarded (internal:shared:112:26) {
  [cause]: Error: EEXIST: file already exists, mkdir '/home/alw/.local/share/opencode/log'
}
```

The spike's recorded LD_FAST-harness error (`Error: EEXIST: file already exists, mkdir
'/tmp/opencode'`, raw/unwrapped) is the **same failure class** on the runtime dir
(`fakefs/tmp/opencode` — empty, created 19:28:54 by the previous agent session; `--version`
never reaches it, serve/TUI modes would). The historical invocation that produced the
`/tmp/opencode` variant could not be reconstructed (current-state runs always hit the log
dir first); the mechanism below covers both.

## 3. Mechanism (proven by the proot-vs-native differential)

Same binary, same on-disk state, two exec paths:

- **proot fallback (A): works.** proot translates *every* syscall (incl. raw inline `svc #0`)
  → opencode's existence check (statx) sees the guest view → log dir exists → mkdir skipped →
  clean run.
- **native LD_FAST (A2–S): split-brain.** Bun/JSC issues **raw inline `svc #0` statx/openat**
  (the exact hazard the :69–70 routing comment documents) → the existence check **bypasses
  `libvfs_preload`** and hits the **Android host view** (`/home/alw/...` → ENOENT → "missing");
  the subsequent `mkdir` goes through the **PLT hook** → **translated to the guest view**
  (`<rootfs>/home/alw/.local/share/opencode/log` → exists → **EEXIST**) → unhandled → RC=1.
  Any pre-existing persistent state dir (`~/.local/share/opencode/log`, `/tmp/opencode`, …)
  triggers it; FakeFS + rootfs persist across sessions/reinstalls (desktop `/tmp` does not).

Native viability beyond the state-init crash is **good**: the 218 MB ET_EXEC loads via the
guest loader, `$bunfs` chunks parse (no chroot-ng-style corruption), JS runs to opencode's
first dir-creation step.

## 4. Fix assessment (user question: tiny libvfs_preload or env fix?)

- **Env fix: exhausted — NO.** B2 (TMPDIR) / B3 (HOME) / B4 (XDG_DATA_HOME) all ignored:
  opencode v2.1.4 resolves the data dir via getpwuid (`/etc/passwd` → `/home/alw`).
  Rewriting guest `/etc/passwd` pw_dir is system-config with app-wide blast radius — rejected.
- **Tiny PLT-only libvfs_preload fix: NO.** The bypassing calls are raw inline syscalls;
  no PLT hook can see them. (A mkdir-hook "swallow EEXIST-on-dir" hack would lie about
  mkdir(2) semantics for every LD_FAST app — rejected.)
- **Candidate (the hybrid note, §0): selective seccomp `RET_TRAP`.** `libvfs_preload` installs
  a seccomp filter trapping the raw-syscall set (statx/openat/mkdirat family — the chroot-ng
  `unistd_check`-style table is a ready reference) **only for the Bun class** (router-gated:
  `opencode`/`bun`/`bunx` at exec time, or env opt-in), with the existing SIGSYS handler
  translating the path and resuming. That gives one consistent syscall view → native exec
  without PRoot fallback. Scope/risk: seccomp filters are inherited across fork/exec (must be
  installed per-Bun-child, not globally); SIGSYS overhead only on trapped syscalls.
- **Status quo remains correct:** the proot fallback works today (A: RC=0) — this addendum
  records the path to removing it, not a regression.

## 5. Cleanup verification

`files/t55_ldnative_probe.sh`, `files/t55_probe_env.sh`, `files/t55_oc_home`, `files/t55_oc_data`,
`files/fakefs/tmp/{oc_test,oc_host}` removed; `fakefs/tmp/opencode` (agent runtime dir) and
rootfs agent state untouched; `alw_exec_trace.log` gained only its designed append-only trace
lines; no stray processes; live LD_FAST session verified healthy. Host captures kept at
`/tmp/opencode/` (outside repo).