# TASK-059 — LD_FAST Phase 2b: Router Auto-Enable SIGSYS + `opencode serve` Native Parity

**Status:** Done (registered + completed 2026-12-09)
**Owner:** OpenCode / local Linux environment; harness: host repo + wireless adb probes
**Branch:** `main`
**Device:** Xiaomi Pad 8 (`25097RP43G` / yupei), kernel 6.6.118 arm64, wireless adb
`100.78.140.111:39967` (port rotates with wireless debugging state; `adb connect` per session)
**Write scope:** `core/proot/native/ld_fast/vfs_exec_syscall.c`,
`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`, `TASKS.md`,
`docs/tasks/TASK-059/**`. No Kotlin changes expected (router is pure C); no APK operations.

## Purpose

Phase 2 (TASK-058) landed the seccomp `RET_TRAP → SIGSYS` machinery behind a strict
`ALW_LD_FAST_SECCOMP=1` env gate for clean A/B. Phase 2b makes it real for the Bun class:

1. **Router auto-enable**: when the exec router runs a Bun-class target
   (basenames `opencode`/`bun`/`bunx`), inject `ALW_LD_FAST_SECCOMP=1` into the child
   envp — **unless the caller explicitly set `ALW_LD_FAST_SECCOMP` itself** (explicit
   `=0` stays off; any explicit value wins). The new process image's preload constructor
   then installs the trap filter before the Bun runtime's first raw syscall.
2. **Retire the forced PRoot fallback**: remove the `EXEC_KIND_STATIC_ELF` forcing for
   the Bun basenames in `inspect_executable` (`vfs_exec_syscall.c:68–76`) so the class
   takes the standard native loader branch (`lib_ld_fast.so --library-path … --argv0 …`).
   Device-verified precondition: `/usr/bin/opencode` (218 MB) is ET_EXEC **with PT_INTERP**
   (9 phdrs; phdr[1] = PT_INTERP) → natural classification is `EXEC_KIND_DYNAMIC_ELF` →
   loader branch. The `static_proot` branch itself stays for genuinely static ELFs
   (kill-switch preserved).
3. **100% behavior preservation** for non-opted-in apps: the basename helper gates every
   change; other execs take byte-identical paths.

## Design

| Component | Behavior |
|---|---|
| `alw_is_bun_class_name(path)` (new, static) | basename ∈ {`opencode`, `bun`, `bunx`} |
| `inspect_executable` | forced-STATIC_ELF block removed → Bun class classified naturally (DYNAMIC_ELF via PT_INTERP) |
| `route_exec` | `bun_class = alw_is_bun_class_name(effective_path) && !is_static_proot` (a statically-linked bun, if ever, keeps the proot route — proot translates via ptrace, no trap needed) |
| `build_env_for_exec` (+`bun_class` param) | tracks `ALW_LD_FAST_SECCOMP=` in the caller envp; injects `ALW_LD_FAST_SECCOMP=1` only when **absent** and `!strip_preload` |
| Gate semantics (unchanged, `vfs_seccomp.c:343–344`) | strict `strcmp(e,"1")==0` — injection only fills the unset case; explicit user values (incl. `=0`) always win |
| `ALW_EXEC_TRACE` | unchanged — now expected to show `branch=loader` for the Bun class (matrix §10 Phase 2 exit criterion) |

Filter inheritance note: seccomp filters survive fork/exec, so Bun-class children
(opencode-spawned helpers) inherit the active trap; the 20-nr trap set translates exactly
the path-carrying syscalls they would otherwise issue raw. Non-path syscalls fall through
to ALLOW. Sessions that never opt in and never exec the Bun class are unaffected.

## Verification plan (run-as, temp `files/t059/`, 2-attempt stop rule)

1. Host `gcc -fsyntax-only` clean; in-guest gcc build of temp `libvfs_p2b.so` (repo
   sources incl. the router change) + probe; session `.so` md5 recorded before/after.
2. `./gradlew test assembleDebug` — 0 failures (2-attempt stop rule).
3. **Probe A (router auto-enable, NO `ALW_LD_FAST_SECCOMP` passed by the harness)**:
   pre-create the split-brain trigger dirs via the PLT path, then a probe process
   (preloaded, filter OFF) `execve`s `/usr/bin/opencode --version` → router must inject
   and the trap must be active → `opencode v2.1.4`, RC=0 (RC=1/EEXIST would mean the
   injection failed). `ALW_EXEC_TRACE=1` must show `branch=loader` for the opencode exec.
   `ps -A | grep -i proot` → NO_PROOT_PROCESS.
4. **Probe B (`opencode serve --port <free>` native)**: background launch via the router
   (no env var), sleep, then: listen state in `/proc/net/tcp` for the port, HTTP probe if
   a client exists in the guest (else TCP-connect proof), opencode log output, no
   `lib_proot.so` process; clean kill (TERM → verify gone; stragglers KILL).
5. Cleanup `files/t059/` + fakefs artifacts; session `.so` md5 unchanged.

## Acceptance criteria

- [x] AC-01 — Router auto-enable + forced-fallback removal implemented per the table;
        non-Bun exec paths byte-identical; house style; host syntax clean.
- [x] AC-02 — In-guest gcc build green (temp `libvfs_p2b.so`; `SO_BUILD_RC=0`/
        `PROBE_BUILD_RC=0`); session `.so` byte-identical before/after
        (md5 `98d29d508529c94b4b4746037fb98ce3`).
- [x] AC-03 — `./gradlew test assembleDebug` BUILD SUCCESSFUL, 0 failures.
- [x] AC-04 — Probe A: `opencode --version` via the router with **no** env var: RC=0,
        `v2.1.4` banner, `kind=1 branch=loader` trace, NO_PROOT_PROCESS; negative control
        (explicit `ALW_LD_FAST_SECCOMP=0`) respected → RC=1 EEXIST, routing unchanged.
- [x] AC-05 — Probe B: `opencode serve` native via the router: LISTEN externally verified
        (`/proc/net/tcp` st=0A uid=10446, two ports), `Seccomp: 2` in the server process,
        no `lib_proot.so`, clean kill. HTTP-response sub-leg blocked by a device-environment
        TCP-loopback blackhole (Tailscale netd policy routing — evidence §6.2); zero product
        involvement proven (4 clients × 2 uids, incl. a bare static binary).
- [x] AC-06 — Matrix §8/§10 updated; evidence file linked below; TASKS.md flipped;
        temp artifacts cleaned.

## Findings from device verification (2026-12-09)

1. **opencode ELF shape confirmed**: ET_EXEC (non-PIE) **with PT_INTERP** (9 phdrs;
   phdr[1]=PT_INTERP) → natural `EXEC_KIND_DYNAMIC_ELF` → the forcing removal routes it
   to the native loader branch. Evidence §2.
2. **Auto-enable semantics verified A/B**: unset → inject → trap active (RC=0 v2.1.4 with
   the split-brain trigger present); explicit `=0` → respected → no injection → split-brain
   reproduces (RC=1), routing still native. Evidence §5.
3. **TCP loopback from user processes blackholes on this device** — Tailscale
   (`com.tailscale.ipn`) policy-routes loopback-originated traffic from user uidranges into
   VPN table 1026 (tun1-only routes, no `127.0.0.0/8`): `ip rule 13000 … lookup 1026`.
   Affects app uid AND shell uid, all clients, trap on/off — device/ROM networking, not
   ALW. Product IPC is UDS-only (no impact); the old PRoot-fallback serve would hit the
   same wall. Use external LISTEN proofs for future device-side HTTP probes. Evidence §6.2.
4. **Bun TERM quirk**: one of three serve runs needed scripted KILL9 escalation (probe-side
   only).

## Evidence

- [task-059-phase2b-router-autoenable-2026-12-09.md](evidence/task-059-phase2b-router-autoenable-2026-12-09.md)
  — ELF precondition, code anchors, Probe A/B full outputs + negative control, serve
  LISTEN/seccomp proofs, loopback-blackhole mechanism, device-constraint compliance.