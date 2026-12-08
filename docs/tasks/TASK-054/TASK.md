# TASK-054 — Isolated PROOT App Spawn Drops the termux-va LD_PRELOAD Shim (Firefox HW Decode Red) + mpv HW Decoding Default

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Bug fix (TASK-048 codec bridge regression on the TASK-040 isolation path) + user-config default
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** OpenCode / local Linux environment + `adb` (USB `d370854b`)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `core/proot/src/main/java/com/alw/workstation/core/proot/ProotRunner.kt`, `core/proot/src/test/java/com/alw/workstation/core/proot/ProotRunnerTest.kt`, `TASKS.md`, `docs/tasks/TASK-054/**`. Device runtime state (non-repo): guest `~/.config/mpv/mpv.conf`, APK reinstall on `d370854b`.
**Risk:** Low (additive env wiring; no isolation/lifecycle change)
**Status:** **In Progress** — claimed 2026-12-08. Round 1 fix landed + gates green (2026-12-08): `ProotRunner` shim wiring + 2 unit tests, APK reinstalled on `d370854b` (20:06:25). Round 2 (fresh session verification): **AC-03/AC-05 PASS** (isolated spawn carries the guest-path shim without inline preload; `lib_proot.so` domain + `ALW_ISOLATED=1` intact); **AC-06 resolved with a new finding** — mpv VAAPI needs `--vaapi-device=/dev/kgsl-3d0` (default renderD128 fails on KGSL-only env; earlier "mpv clean" was a verbose-log false negative), `mpv.conf` updated on device, HW decode confirmed (`Using hardware decoding (vaapi-copy)`, nv12 VA surfaces). Firefox red diagnosis: user's instance env is COMPLETE in main + RDD — the red is a **gfx-probe (glxtest/EGL) failure** (`FEATURE_FAILURE_GLXTEST_FAILED`, gfxInfo blocklists HW decode), not VA-API. NEW BUG FOUND: `FIREFOX_SHIM`/`generateChromiumWrapper` `export ALW_ISOLATED=1` before `alw-app-exec`, defeating its socket gate → **TASK-040 isolation silently bypassed for all wrapped desktop apps** (user's Firefox ran via LD_FAST fallback). Fix implemented (remove premature export + dedup fix + contributor env parity + regression tests; `./gradlew test assembleDebug` green) — **pending device verification**: (1) device dropped offline (USB + wireless) before probe v3 (`MOZ_GFX_DEBUG=1`) capture; (2) isolated-PROOT Firefox health (probe v2 stalled at first-run profile init, no content process) must be confirmed before shipping the gate fix, to avoid regressing desktop Firefox.

**User constraint (2026-12-08):** crash isolation (TASK-040 `alw-app-exec` → `app_spawn` → isolated PRoot domain) **must remain enabled and functional**. The `ALW_ISOLATED=1` session-env bypass workaround was explicitly rejected by the user; do not add it to the profile or any generated env.

---

## 1. Problem Statement

Desktop-launched Firefox (and any app started through an `alw-app-exec` wrapper) reports **Hardware Decoding = Unsupported (red)** in `about:support`, even though the TASK-048 termux-va bridge is healthy (`vainfo`/`ffmpeg` PASS under LD_FAST, daemon alive, socket bound).

**Root cause (proven on-device 2026-12-08, `d370854b`):**

1. The `/usr/local/bin/firefox` wrapper (`FIREFOX_SHIM`) exports the MOZ_* vars and appends `libtva_drm_shim_wayland.so` to `LD_PRELOAD`, then delegates to `alw-app-exec` (TASK-040 crash isolation).
2. `alw-app-exec` sends `app_spawn <cmd>` over `alw-host.sock`; `ProotAppLauncher.spawnApp()` rebuilds the launch command via `ProotRunner.buildLaunchCommand()` and runs the target under `/usr/bin/env -i` — **a fresh environment built from `EnvironmentGenerator` only**.
3. The wrapper's `LD_PRELOAD` export is **lost**: `ProotRunner` never sets `LD_PRELOAD` (unlike `LdFastRunner`, which appends the shim globally per TASK-048 Phase 4). `SandboxIsolationContributor` sets `MOZ_DISABLE_*` but no preload.
4. Without the shim, the guest libdrm/VA-API path cannot reach the host `termux-va` `AMediaCodec` daemon → `vainfo` fails with `Failed to a DRM display for the given device` → Firefox's VA-API probe fails → `about:support` red.

**On-device A/B proof** (isolated spawn via `alw-app-exec /bin/sh /tmp/vaspawn.sh`, same env, only `LD_PRELOAD` differs):

| Condition | Result |
|---|---|
| Isolated spawn env as-is (no shim) | ❌ `Failed to a DRM display for the given device` |
| Same spawn + `LD_PRELOAD=/usr/lib/libtva_drm_shim_wayland.so` | ✅ PASS — termux-va bridge, H.264/HEVC/VP9 profiles |

Secondary finding (same investigation): the `opencode` agent session running on the tablet under a bare `lib_proot.so` spawn also lacks the shim preload (and the turnip mount), so its `vainfo` probes fail and it probe-walks non-existent subsystems (Vulkan/V4L2/mediacodec). The correct guest HW-video path is **VA-API/termuxva only**. mpv additionally never uses the hardware engine by default because mpv's built-in default is `hwdec=no`.

## 2. Fix

### 2a. `ProotRunner.buildLaunchCommand` — wire the shim into isolated spawns

Mirror the `LdFastRunner` TASK-048 Phase-4 block: when `executionBackend == LD_FAST` && `driverMode == FREEDRENO_KGSL` && `usr/lib/libtva_drm_shim_wayland.so` exists in the rootfs, append the **guest-visible path** `/usr/lib/libtva_drm_shim_wayland.so` to `LD_PRELOAD` (deduplicated). The isolated process runs under PRoot, so the guest path is correct (verified by the A/B proof above). `LdFastRunner`'s host-path + libvfs_preload-first logic does not apply here (the PROOT path does not use `libvfs_preload`).

Crash isolation is untouched: `ProotAppLauncher`, `alw-app-exec`, and the two-stage teardown keep working exactly as before; the fix only adds one env entry to the isolated spawn.

### 2b. Guest `~/.config/mpv/mpv.conf` — mpv HW decoding default

Create `/home/alw/.config/mpv/mpv.conf` (file absent; non-destructive) with `hwdec=vaapi-copy` so plain `mpv file.mp4` uses the Adreno codec engine through the termux-va bridge instead of CPU software decode. Verified working on-device: `mpv --hwdec=vaapi-copy /tmp/test1080.mp4` under the LD_FAST session runs clean (`VO: [gpu-next]`, no errors). Provisioning-time deployment for clean installs is recorded as a follow-up, not in this task's scope.

## 3. Acceptance Criteria

- **AC-01:** Unit tests cover the new wiring: shim present + LD_FAST + FREEDRENO_KGSL → `LD_PRELOAD` contains the guest shim path; shim file absent → no tva entry; PROOT backend → no tva entry. `./gradlew test assembleDebug` 100% green.
- **AC-02:** APK reinstalled on `d370854b` (`adb install -r` Success).
- **AC-03:** After app/session restart: isolated spawn through `alw-app-exec` carries the shim without inline `LD_PRELOAD` — `vainfo --display drm --device /dev/kgsl-3d0` inside an isolated spawn PASSes (vaspawn-style probe).
- **AC-04:** Desktop Firefox `about:support` reports Hardware Decoding supported (manual GUI check on the Pad 8; user-performed).
- **AC-05:** Crash isolation still functional: `alw-app-exec` still delegates via `app_spawn`, isolated apps still run under `lib_proot.so` in their own ptrace domain; no `ALW_ISOLATED` bypass added anywhere.
- **AC-06:** `mpv.conf` deployed on `d370854b`; plain `mpv` in a session uses `vaapi-copy` (verify decode path in session log or `--msg-level=vd=v`).

## 4. Risks & Mitigations

- **Isolation regression:** the change is env-only inside `buildLaunchCommand`; no lifecycle/mount changes. Existing `ProotRunnerTest` suite guards the rest of the command shape.
- **Double preload (wrapper + spawn):** the wrapper appends the shim to its own `LD_PRELOAD`, but the isolated spawn never sees the wrapper's env (`env -i`); when isolation is bypassed (`ALW_ISOLATED=1`, not our path) `FIREFOX_SHIM`'s dedup guard prevents duplication. No conflict.
- **Shim absent on fresh rootfs:** gated on `File(...).isFile` — clean installs without the shim simply get no preload entry (same guard as `LdFastRunner`).
- **mpv.conf user-config invariant:** file is created only because it does not exist; never overwritten if the user adds one later (device-side one-time creation).

## 5. Evidence

- Diagnosis + A/B proof + process/env forensics + fix + gates (build/install/mpv.conf): [evidence/diagnosis-2026-12-08.md](evidence/diagnosis-2026-12-08.md)
- Round-2 fresh-session verification (AC-03/05 PASS, mpv vaapi-device finding, glxtest root-cause direction, isolation-gate bug + fix): [evidence/verification-round-2.md](evidence/verification-round-2.md)
- Post-restart on-device verification (AC-03/04/05/06 re-run on the gate-fix APK, isolated-PROOT Firefox health, MOZ_GFX_DEBUG probe): pending — device offline.
