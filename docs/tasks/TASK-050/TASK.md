# TASK-050 — LD_FAST Terminal & App Compatibility Polish (pacman in `kitty`, PTY job control, absolute `DT_NEEDED`, terminal CWD)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Execution-backend compatibility polish (terminal, job control, loader resolution, session UX)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Current session (2026-12-07 take-over) / local Linux environment + wireless `adb` `192.168.51.161:42689` (Xiaomi Pad 8, `25097RP43G`)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Dev framework:** v0.2
**Write scope (Allowed Files):** see section 6.
**Risk:** Medium (loader-level changes in AC-03 can regress every LD_FAST process — see §5)
**Priority:** **P0** (blocks on-device package management and interactive shell usability; parks TASK-049)
**Status:** **In Progress** — Phase 0 evidence probes running (taken over 2026-12-07). Unblocks the parked [TASK-049](../TASK-049/TASK.md).
**Depends on:** TASK-041 (LD_FAST backend, `libvfs_preload`, `lib_ld_fast.so` staging), TASK-042 (VFS storage/`statvfs` fixes, landed), TASK-043 (LD_FAST Firefox env), TASK-046 (live-session verification harness conventions). [TASK-049](../TASK-049/TASK.md) stays parked on hold until this task is done.

**Verification target:** Xiaomi Pad 8 (Snapdragon 8s Gen 4 / Adreno 825, HyperOS, non-root), live Hyprland `LD_FAST` session (`DriverMode.FREEDRENO_KGSL`) plus the `run_ldfast.sh` / `run_ldfast2.sh` harness.

---

## 1. Problem Statement

The `LD_FAST` desktop renders and runs apps, but the terminal-facing experience still fails four
workstation-grade requirements:

1. **`pacman` is broken inside live `kitty` sessions (AC-01).** `pacman -S <pkg>` inside a live
   `LD_FAST` `kitty` session warns `couldn't find or create package cache, using /tmp/ instead`
   and then fails with `cannot open package file` on the downloaded `.pkg.tar.xz` files — while
   the same operation through the `run_ldfast.sh` harness succeeds. On-device package
   installation must work from `kitty` directly, without the harness.
2. **PTY job control is unverified (AC-02).** The TASK-041 SUBTASK-3 design
   ([SUBTASK-3 spec](../TASK-041/subtasks/SUBTASK-3-terminals-pty.md)) is implemented in
   `vfs_pty.c` (foreground-pgrp table, `tcgetpgrp`/`tcsetpgrp` hooks, raw-ioctl fallback), but
   the SUBTASK-3 pass/fail probes were never recorded as on-device evidence, and the
   SIGTTIN/SIGTTOU self-stop residual (interactive `bash -i`, `fish`, `Ctrl+C`, `Ctrl+Z`)
   is unverified in the live session.
3. **Absolute `DT_NEEDED` entries do not resolve (AC-03).** Binaries and libraries whose
   `DT_NEEDED` entries carry absolute paths — e.g. `mpv` → `/usr/lib/libmujs.so` — fail to
   load under `lib_ld_fast.so` / `libvfs_preload`, and today work only after manual binary
   patching. The loader must resolve absolute `DT_NEEDED` to
   `$ALW_LD_FAST_ROOT/usr/lib/...` automatically.
4. **New terminals open in the wrong directory (AC-04).** A newly opened `kitty` terminal starts
   in the host profile root (`/data/data/com.alw.workstation/files/rootfs/archlinux-default`)
   instead of `/home/alw`.

## 2. Current state (2026-12-07 source audit — planning-only, no device probes)

### 2.1 AC-01 — pacman cache inside live sessions

- `core/proot/src/main/java/com/alw/workstation/core/proot/provisioning/ArchProvisioningScriptBuilder.kt`
  (~lines 100–101) appends `CacheDir = /var/cache/pacman/pkg` under `[options]` of
  `/etc/pacman.conf` when the directive is missing, and TASK-042's `statvfs`/`statfs`
  translation clears the `[Read-only]`/`100%` picture that previously broke pacman's
  disk-space checks. `run_ldfast.sh` sessions succeed — so the failure is
  **session-environment specific**, not a provisioning-state default.
- Suspect axes to discriminate in Phase 0 (record `/proc/<pid>/environ` diff evidence before
  changing code): env divergence between the `run_ldfast.sh` invocation env and the
  GUI-session child env (`LD_PRELOAD`/`LD_LIBRARY_PATH` propagation through the
  `alw-gui-run` shim chain, `ALW_*` VFS root variables, `TMPDIR`); existence/permissions of
  `/var/cache/pacman/pkg` as seen from inside the `kitty` session; pacman's cache-dir
  validation path (e.g. `statvfs`/`access` on the translated path) and where the downloaded
  `.pkg.tar.xz` lands before the `cannot open package file` failure.

### 2.2 AC-02 — PTY job control

- `core/proot/native/ld_fast/vfs_pty.c` (~lines 168–240) already implements the SUBTASK-3
  design: fixed 64-slot foreground-pgrp table (`ALW_MAX_PGRP_FDS`), `tcgetpgrp()` =
  table → raw `TIOCGPGRP` ioctl → calling process's own pgrp fallback (this is what prevents
  the `bash -i` SIGTTIN self-stop), `tcsetpgrp()` = store + best-effort raw `TIOCSPGRP`
  that must not fail the call, and `TIOCSPGRP` routed through the pty ioctl swallow set.
- Remaining gap: SUBTASK-3's V1–V3 probes (`PGRP_ROUNDTRIP OK`, `BASH_STATE RUNNING`,
  `JOB_OK`) were never recorded as evidence; `fish`'s job control, `Ctrl+C` (SIGINT
  delivery to the foreground group) and `Ctrl+Z` (SIGTSTP + `fg`/`bg` resume) are
  unverified in the live session; the deployed `libvfs_preload.so` build must be proven
  to match this source.

### 2.3 AC-03 — absolute `DT_NEEDED` resolution

- Repo fact: no `DT_NEEDED`-related handling exists anywhere under
  `core/proot/native/ld_fast/` (grep: 0 matches).
- `lib_ld_fast.so` is the staged/patched glibc `ld-linux-aarch64.so.1`
  (`core/proot/native/ld_fast/patch_ld_linux.py`: fixed-path staging + `svc #0` rewrites for
  Android-blocked syscalls such as `rseq`). glibc's `_dl_map_object()` opens an
  absolute `DT_NEEDED` name directly through the loader's own syscall wrappers, which
  bypass the preload's PLT-level `open`/`openat` hooks — so `/usr/lib/libmujs.so` is opened
  against the Android root and fails.
- Fix candidates (decide from the Phase 0 diagnosis, keep the fallback path intact):
  - **Loader staging patch:** extend `patch_ld_linux.py` to route the staged loader's
    absolute-path opens through an `$ALW_LD_FAST_ROOT` prefix (env-gated, applied at staging
    time, no per-binary work).
  - **Exec-router normalization:** extend the `vfs_exec_syscall.c` exec router to rewrite
    absolute `DT_NEEDED` strings at exec time (memfd staging), turning today's manual binary
    patching into an automatic translation.
  - **Preload-level:** only if the Phase 0 diagnosis proves the loader's opens actually
    transit an interposable PLT (unlikely for ld-linux, but cheap to probe).

### 2.4 AC-04 — terminal default working directory

- The live session's `kitty` instances inherit their CWD from the `start-hyprland` /
  `alw-gui-run` shim chain whose working directory is the host profile root
  (`files/rootfs/archlinux-default`), so kitty's default spawn CWD (and its children) is that
  host path, visible to the guest as `/data/data/.../archlinux-default`.
- Fix candidates (confirm the mechanism in Phase 0 before editing): `chdir "$HOME"` (or
  `chdir /home/alw`) in the shim/env.d before exec; kitty's `cwd` config option in the
  synthesized guest config; or a `chdir`/`getcwd` translation in `libvfs_preload` (a `chdir`
  fallback hook already exists in `vfs_pty.c`).

## 3. Phases

### Phase 0 — Evidence-gathering probes (read-only, no source changes)

- **P0-1 pacman:** inside the live session, record the full env of a kitty-spawned shell vs a
  `run_ldfast.sh` shell (`/proc/<pid>/environ`), `ls -la /var/cache/pacman/pkg`,
  `pacman-conf CacheDir`, and a failing `pacman -S --needed <small-pkg>` with
  `ALW_AHB_DEBUG`-style VFS tracing enabled; pinpoint where the `.pkg.tar.xz` is written and
  which open fails (strace unavailable → use preload debug env).
- **P0-2 job control:** run SUBTASK-3's V1–V3 probes unchanged against the deployed
  `libvfs_preload.so`; record `.so` size/mtime vs the source-built size.
- **P0-3 DT_NEEDED:** `readelf -d /usr/bin/mpv | grep NEEDED` (or any absolute-NEEDED
  binary present) and reproduce the load failure with the preload debug env.
- **P0-4 CWD:** from a live session, open kitty via the Hyprland keybind/menu and record
  `$PWD`/`pwd`, plus the CWD chain of the shim (`/proc/<ppid>/cwd`).

### Phase 1 — AC-01 pacman in live kitty

- Apply the diagnosed fix (expected locus: shim env wiring, `LdFastRunner.kt` env export, or
  provisioning `pacman.conf` handling; touch `libvfs_preload.c` sources only if a concrete
  VFS/syscall bug is reproduced).
- Pass gate: `pacman -S --needed <small-pkg>` completes end-to-end from kitty (no cache
  warning, no `cannot open package file`), and a subsequent `pacman -Syu` in the same
  session exits 0.

### Phase 2 — AC-02 PTY job control

- Close the residual SIGTTIN/SIGTTOU gaps (SUBTASK-3 Work-Plan step 5 scope only — signal
  handling, no further mechanism changes); rebuild in-guest with guest `gcc` per the
  SUBTASK-3 deploy loop; verify V1–V3 live.
- Pass gate: interactive `bash -i` and `fish` never self-stop ("no job control" gone);
  `Ctrl+C` interrupts, `Ctrl+Z` suspends, `fg` resumes a foreground job, a background job
  completes without stopping the shell; V1–V3 recorded as evidence.

### Phase 3 — AC-03 absolute `DT_NEEDED`

- Implement the selected fix (loader staging patch preferred; exec-router normalization
  fallback) with an env kill switch (`ALW_ABSOLUTE_DT_NEEDED=0`) to restore today's behaviour.
- Pass gate: `mpv` (or a probe binary with an absolute `/usr/lib/...` `DT_NEEDED`) loads and
  runs under `LD_FAST` with **no manual binary patching**; `ldd` inside the session resolves
  the absolute entry to `$ALW_LD_FAST_ROOT/usr/lib/...`; relative `DT_NEEDED` resolution and
  `LD_LIBRARY_PATH` behaviour unchanged.

### Phase 4 — AC-04 terminal CWD

- Apply the diagnosed fix so every new terminal (keybind/menu autostart and manual spawn)
  starts in `/home/alw`.
- Pass gate: newly opened kitty reports `pwd` = `/home/alw`; the session compositor and rice
  scripts that run before it are unaffected.

### Phase 5 — Regression & evidence

- Re-run the standing gates: SUBTASK-1 probes P1, P4–P7 (DNS, `/dev/shm`, locale, desktop),
  `bash -c true` ×10 benchmark sanity, `firefox --headless --screenshot` (TASK-043), live
  Hyprland boot with quickshell/waybar (TASK-041), and the TASK-049 kill-switch parity check
  (`ALW_AHB_POOL=0` fallback renders).
- `./gradlew test assembleDebug` 100 % green (update provisioning/Kotlin unit tests if any
  generated-script text changed).

## 4. Acceptance Criteria

| ID | Criterion | Gate |
|---|---|---|
| **AC-01** | Inside a live `LD_FAST` `kitty` session, `pacman -S --needed <pkg>` completes end-to-end: no `couldn't find or create package cache` warning, no `cannot open package file` failure on `.pkg.tar.xz`; root cause recorded in evidence | on-device |
| **AC-02** | Interactive `bash -i` and `fish` in kitty show working job control with no SIGTTIN self-stop: `Ctrl+C` interrupts, `Ctrl+Z` suspends, `fg`/`bg` work; SUBTASK-3 probes V1–V3 (`PGRP_ROUNDTRIP`, `BASH_STATE RUNNING`, `JOB_OK`) pass and are recorded as evidence | on-device |
| **AC-03** | Binaries/libs with absolute `/usr/lib/...` `DT_NEEDED` entries (probe: `mpv` → `/usr/lib/libmujs.so` or equivalent) load and run under `lib_ld_fast.so` / `libvfs_preload` resolving to `$ALW_LD_FAST_ROOT/usr/lib/...` with no manual binary patching; kill switch restores today's behaviour | on-device |
| **AC-04** | A newly opened kitty terminal starts with CWD `/home/alw` (not `/data/data/.../archlinux-default`), from both the Hyprland keybind/menu and a manual spawn | on-device |
| **AC-05** | Regression parity: `run_ldfast.sh` baselines intact (DNS, `/dev/shm`, `bash -c true` benchmark, Firefox headless, Hyprland desktop boot with quickshell/waybar); `./gradlew test assembleDebug` 100 % green | host + on-device |

## 5. Risks & mitigations

- **AC-01 root cause may sit in guest state, not code** (stale pacman DB, half-created cache
  dir from an earlier broken attempt) — Phase 0 evidence first; provisioning-script changes
  only if the generated text is actually wrong.
- **AC-03 loader changes regress every LD_FAST process** — the staged-loader patch must be
  env-gated (`ALW_ABSOLUTE_DT_NEEDED=0` kill switch), applied at staging time only, and
  validated against the Phase 5 regression set before deploy; if the glibc loader path
  proves unpatchable, record a scope change on the board instead of shipping per-binary
  patching as a workaround.
- **AC-02 job-control hooks regress kitty/quickshell PTY behaviour** (they already rely on
  the vfs_pty hooks) — keep SUBTASK-3's two-attempt stop rule; verify the quickshell launch
  and SUBTASK-1 probe set as the regression gate.
- **AC-04 CWD fix breaks relative-path assumptions** in rice scripts or kitty configs —
  prefer the shim-side `chdir` (host process CWD) over config rewrites; verify the desktop
  autostart chain still finds its assets.
- **Device/harness drift** — the historical `files/run_ldfast.sh` helper path went stale once
  already (TASK-049 evidence); re-verify the harness entry point at Phase 0 start.

## 6. Allowed Files (write scope)

- `core/proot/native/ld_fast/` — `vfs_*.c`, `vfs_internal.h`, `vfs_pty.c`, `vfs_exec_syscall.c`,
  `ld_fast_launch.sh`, `build_vfs_preload.sh`, `patch_ld_linux.py`
- `core/proot/src/main/java/com/alw/workstation/core/proot/LdFastRunner.kt` (env wiring only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/ProotRunner.kt` (env wiring only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/provisioning/ArchProvisioningScriptBuilder.kt`
  (pacman.conf / ld_fast staging text only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/shim/RiceShimGenerator.kt`
  (`alw-gui-run` shim, CWD fix)
- `core/session/src/main/java/com/alw/workstation/core/session/EnvironmentGenerator.kt`
  (only if a new kill-switch env var is introduced)
- `core/session/src/main/java/com/alw/workstation/core/session/ConfigSynthesizer.kt`
  (synthesized kitty/Hyprland user config, CWD fix)
- Tests: `core/proot/src/test/**`, `core/session/src/test/**`
- `docs/tasks/TASK-050/**`, `TASKS.md`

Out of scope: guest Mesa/freedreno sources, `bridge/wayland/**` (TASK-049 owns the presenter),
`wayland_bridge.cpp`, `InputDispatcher.kt`, rootfs content other than provisioning-generated
text, and any KGSL AHB-pool spike work (that stays parked in TASK-049 until this task closes).

## 7. Evidence

- `docs/tasks/TASK-050/evidence/phase-0-probes.md` — harness health, per-AC probe
  results (AC-01 pacman chain + root cause, AC-02 SUBTASK-3 V1–V3 + fish, AC-03
  on-device hook/one-shot/kill-switch + state-cache timings + host synthetic-ELF
  tests, AC-04 root cause + live symptom reproduction), device findings
  (HyperOS background network, benign proot chdir noise, shim re-staged at launch,
  kitty window startup flakiness known issue).
- `docs/tasks/TASK-050/evidence/verification.md` — per-AC verification status,
  regression gates (`./gradlew test`, `assembleDebug`), deploy provenance
  (preload MD5, APK reinstall), AC-03 design decision record, board findings.

## 8. History

- **2026-12-08** — Phase 0 probes completed on device (USB ADB only; wireless
  offline): AC-01 pacman chain RC=0 with root cause recorded (aarch64
  `faccessat2`/`statvfs` divergence, fixed in the VFS syscall layer); AC-02
  SUBTASK-3 V1–V3 + fish probes pass (no new hook attempts, stop rule respected);
  AC-03 hook/one-shot/kill-switch verified on device, normalizer state cache
  added (cold 15.2 s → warm 0.45–0.71 s) + host synthetic-ELF tests pass;
  AC-04 root cause confirmed (`LdFastRunner` inherited `workingDir`) and live
  symptom reproduced (fish prompt CWD `/d/d/c/files` under the old shim).
- **2026-12-08** — Implementation: `resources/alw/fix-dt-needed.py` shipped as a
  classpath resource and materialized in provisioning Step 2 (pacman
  PostTransaction hook + script, before the first transaction) with a one-shot
  normalization pass at the end of Step 8; `KITTY_SHIM` gains the guarded
  `cd "$HOME"` (AC-04). New unit tests: `RiceShimGeneratorTest`
  `testKittyShimStartsInHomeDirectory`, `ArchProvisioningScriptBuilderTest`
  `testAbsoluteDtNeededNormalizerWired`. Gates: `./gradlew test` and
  `assembleDebug` green; debug APK reinstalled; fresh session stages the fixed
  shim (verified in the deployed file).
- **2026-12-08** — Board findings recorded: AC-03 design decision (pacman hook +
  same-size `.dynstr` rewrite instead of loader surgery — the loader's raw
  `openat` wrappers are not interposable and dlopen never passes the exec
  router); HyperOS background-network restriction (foreground the app before
  guest DNS/TCP); `proot warning: can't chdir` is benign init noise; the app
  re-stages shims at every session launch (manual mid-session deploys are
  clobbered); kitty window startup under the LD_FAST session is slow/flaky
  (known issue, outside AC-01..04 chains).
- **2026-12-07** — Taken over by the current session (owner/harness assigned); Phase 0 probe execution started; wireless ADB `192.168.51.161:42689` verified online.
- **2026-12-07** — Registered from the 2026-12-07 session reports (live-kitty pacman failure,
  SUBTASK-3 job-control evidence gap, `mpv` absolute `DT_NEEDED`, terminal CWD). Planning-only
  change; no device probes executed during drafting. Registered on the board as **Ready (P0)**;
  [TASK-049](../TASK-049/TASK.md) parked on hold until this task is done.
