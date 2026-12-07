# TASK-048 — Hardware Video Codec Bridge: Android `AMediaCodec` ↔ Guest Mesa VA-API (`LD_FAST`)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Hardware media codec bridge (host NDK `AMediaCodec` daemon ↔ guest VA-API frontend)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Antigravity / local Linux environment + `adb` (USB `d370854b`)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `docs/tasks/TASK-048/**`, `TASKS.md`, `docs/tasks/TASK-048/evidence/**`. Implementation scope (Option 1, approved): `core/proot/src/main/jniLibs/arm64-v8a/lib_termux_va.so` (packaged `termux-va` daemon binary), `core/proot/src/main/java/com/alw/workstation/core/proot/TermuxVaDaemonManager.kt` + `SessionCleanupCoordinator.kt` teardown integration, `core/session/` env wiring (`EnvironmentGenerator.kt`), `core/proot/` (`LdFastRunner.kt` env export). `libvfs_preload` untouched unless `vainfo` reproduces a concrete socket/memfd failure.
**Risk:** Medium
**Status:** **In progress** — Phase 1 implementation + Phase 3 on-device gates verified (2026-12-07): daemon build/packaging + `./gradlew test assembleDebug` 100% green (295 tests, 0 failures); on-device `vainfo` PASS, `ffmpeg` HW encode+decode PASS (speed=0.41x / 3.6x), daemon teardown PASS (zero orphans/stale sockets). Firefox 1080p60 (AC-04) + software-vs-hardware CPU% comparison (AC-03) pending manual verification on Pad 8. Evidence linked in section 8.
**Depends on:** TASK-035 (Freedreno KGSL default + `DriverMode.FREEDRENO_KGSL`), TASK-041 (LD_FAST execution backend), TASK-042 (writable `/dev/shm` + VFS storage), TASK-043 (memfd/SHM SELinux constraint), TASK-025 (guest provisioning + rice shims).

**Verification target:** Xiaomi Pad 8 (`d370854b`, Snapdragon 8s Gen 4 / Adreno 825, Android 16 / HyperOS 2.0, non-root), live `LD_FAST` session with `DriverMode.FREEDRENO_KGSL`, hardware H.264/HEVC/VP9 decode+encode via host `AMediaCodec` daemon bridged to guest Mesa VA-API (`termuxva` / `libtva_drm_shim_wayland.so`), `ffmpeg` VA-API transcode, live browser 1080p60 playback, clean daemon teardown.

---

## 1. Problem Statement

Guest Arch rootfs under `LD_FAST` has no hardware video codec path: the guest Mesa VA-API frontend (`libva` 2.2400.0) exists but has no working VA driver backed by the Adreno 825 hardware codec engine. `ffmpeg` software `libx264`/`libvpx` transcodes burn CPU (8 cores, ~465–800% under load), and browser 1080p60 playback falls back to CPU decode. The host Android NDK exposes `AMediaCodec` (Qualcomm hardware codec engine on Adreno 825) but the guest cannot reach it directly — Android SELinux + the VFS translation layer block direct `AMediaCodec` usage from guest processes.

**Goal:** bridge host `AMediaCodec` ↔ guest Mesa VA-API via a DMD v3 wire protocol over a Unix domain socket + SHM, so guest `ffmpeg`/browser codec calls land on the Adreno 825 hardware codec engine instead of CPU software codecs.

## 2. Phase 0 Guest Audit (2026-12-07, `d370854b`, via `files/run_ldfast.sh`)

Recorded findings (no source changed):

**Guest VA-API / termuxva files already installed:**
- `/usr/lib/libtva_drm_shim_wayland.so` — **67,528 B** (Dec 5), exports `drm*` symbols (`drmGetDevices`, `drmGetDevices2`, `drmIoctl`, `drmGetVersion`, …) + `dlsym` (libdrm interposer). This is the **DMD v3 wire-protocol shim** over libdrm — the guest-side bridge component.
- `/usr/lib/libva.so.2.2400.0` + `libva-drm.so.2.2400.0`, `libva-glx.so.2.2400.0`, `libva-wayland.so.2.2400.0`, `libva-x11.so.2.2400.0` — **Mesa VA-API frontend 2.2400.0** present (all four backends).
- `/usr/lib/dri/termuxva_drv_video.so` — **symlink → `../libgallium-27.0.0-arch1.94.so`**. **Correction (2026-12-07):** this IS the real Mesa `termuxva` VA-API megadriver — Mesa bundles `src/gallium/frontends/va/tva_*` inside `libgallium-*.so`, so `LIBVA_DRIVER_NAME=termuxva` loads a complete VA-API driver backed by the freedreno/KGSL stack. **No guest Mesa rebuild is needed**; the guest side is already complete except for installing `libva-utils` (for `vainfo`).
- `vainfo` — **NOT installed** (`/usr/bin/vainfo` missing). Need `libva-utils` via `pacman -S libva-utils` (Arch ARM aarch64 repo) before AC-02 can pass.
- `ffmpeg` — present (`/usr/bin/ffmpeg`); `firefox` — present (`/usr/bin/firefox`); **chromium absent** (no `/usr/bin/chromium`, no `/opt/chromium`). Browser AC will use Firefox.
- `/opt/` contains: `alw`, `antigravity-2`, `blender`, `drivers`, `ffmpeg`, `firefox`.
- No `libtermuxva*` files in `/usr/lib` — only `libtva_drm_shim_wayland.so` (the shim IS the termuxva bridge component).

**`libvfs_preload.c` (now split into `vfs_*.c`) abstract-socket / memfd handling:**
- `translate_sockaddr_un` in `vfs_net_dns.c`: abstract sockets (`sun->sun_path[0] == '\0`) **pass through unchanged** (return 0, no translation) — good for `dmd-shm-*` abstract Unix sockets used by the DMD v3 wire protocol.
- 108-byte `sun_path` guard: paths longer than 108 bytes use `/proc/self/fd/<dirfd>/<base>` (`O_PATH | O_CLOEXEC` open of parent dir) — relevant if the codec daemon socket path exceeds 108 bytes.
- Memfd/SHM: `vfs_fs_stat.c` hooks `F_GET_SEALS` (`F_SEAL_SHRINK`) / `F_ADD_SEALS` (0) for `/dev/shm` fds via `is_shm_fd()` (readlink `/proc/self/fd/<fd>` for `/dev/shm/` or `/tmp/shm/`). **TASK-043 SELinux memfd constraint:** Android SELinux denies `open("/proc/self/fd/<memfd>", O_RDONLY)` → guest falls back to `/dev/shm` (`f2fs`) where `fcntl(F_GET_SEALS)` returns `EINVAL` → hooked to return `F_SEAL_SHRINK`. SHM fallback lives under `<fakefs>/dev/shm` (`MOUNT_REWRITE` in `vfs_core.c`: `/dev/shm` → `<fakefs>/dev/shm` or `<profile>/tmp/shm`).
- `shm_open` / `shm_unlink` hooked to translate `/dev/shm/<name>` → `<fakefs>/dev/shm/<name>` (real `openat`/`unlink` on the fakefs path).

**Repo module layout (write-scope pinning):**
- `core/proot/native/ld_fast/` — `build_vfs_preload.sh`, `ld_fast_launch.sh`, `patch_ld_linux.py`, `vfs_core.c`, `vfs_dri.c`, `vfs_exec_syscall.c`, `vfs_fs_stat.c`, `vfs_internal.h`, `vfs_net_dns.c`, `vfs_pty.c` (the `libvfs_preload.so` source split).
- `core/session/` — `SessionController.kt`, `SessionCleanupCoordinator.kt`, `EnvironmentGenerator.kt`, `ConfigSynthesizer.kt`, `CompositorOrchestrator.kt`, `GuestProcessReaper.kt`, `HyprlandIpcClient.kt`, `model/`, `ProfileRepository.kt`, `ProfileValidator.kt`, `rice/`, `SessionState.kt`.
- `core/proot/` — `LdFastRunner.kt`, `ProotRunner.kt`, `AngleBundleContributor.kt`, `CorePinningContributor.kt`, `FuseSymlinkContributor.kt`, `driver/`, `emulator/`, `fakefs/`, `model/`, `oci/`, `opencl/`.
- `app/` — `MainActivity.kt`, `WorkstationApp.kt`, `ui/` (`configurator`, `dashboard`, `driverstore`, `session`, `terminal`, `theme`, `wizard`), `service/` (`WorkstationService.kt`, `AlwKeyInterceptService.kt`, `AccessibilityHealer.kt`).
- `bridge/wayland/` — `wayland_presenter.cpp`, `wayland_bridge_internal.h`, `audio_bridge.cpp`, `audio_bridge.h`, `wayland_clipboard_relay.cpp`, `wayland_input.cpp`, `wayland_jni.cpp`, `pty_bridge.cpp`, `CMakeLists.txt`.
- Gradle modules: `:app`, `:core:session`, `:core:proot`, `:bridge:wayland` (`settings.gradle.kts`).

## 3. Architecture

```
Guest (LD_FAST)                          Host daemon (AMediaCodec)
ffmpeg / browser codec calls ─┐          ┌─ AMediaCodec (Adreno 825 hardware codec engine)
Mesa VA-API frontend (libva) ─┼─► DMD v3 wire protocol ────────►│   H.264/HEVC/VP9 decode+encode
termuxva / libtva_drm_shim ──┐          │   Unix domain socket (abstract, dmd-shm-*)
                            │          │   SHM buffer sharing (<fakefs>/dev/shm)
                            ▼          ▼
Guest VA-API driver interface ─┐        ┌─ SessionController lifecycle (start/stop daemon)
DMD wire messages ─────────────┼────────►│   SessionCleanupCoordinator.closeAllSessions()
                            │            │   (teardown: no leaked AMediaCodec / stale sockets)
                            └────────────└──► evidence: vainfo, ffmpeg transcode, browser playback
```

**Host-side components (future implementation):**
- `core/proot/native/codec/` — C daemon source: `AMediaCodec` decoder/encoder pool (H.264 AVC, H.265 HEVC, VP9), DMD v3 wire-protocol framing over a Unix domain socket (abstract `dmd-shm-*` name) + SHM buffer sharing, lifecycle hooks into `SessionController` / `SessionCleanupCoordinator`.
- `core/proot/src/main/java/com/alw/workstation/core/proot/codec/MediaCodecDaemon.kt` — Kotlin daemon lifecycle manager (start on session launch, teardown on `closeAllSessions()`).
- `core/session/` integration — `SessionController.kt` (daemon start/stop tied to session state), `SessionCleanupCoordinator.kt` (daemon teardown added to `closeAllSessions()` purge list).
- `app/` — codec toggle UI (Dashboard/HUD) + `StackProfile` codec backend field.

**Guest-side components (already present, verified in Phase 0):**
- `termuxva_drv_video.so` → `libgallium-27.0.0-arch1.94.so` symlink — the **real** Mesa `termuxva` VA-API megadriver (Mesa bundles `src/gallium/frontends/va/tva_*` inside libgallium). Guest VA driver selection via `LIBVA_DRIVER_NAME=termuxva`; no rebuild required.
- `libva` 2.2400.0 frontend (drm/glx/wayland/x11 backends) — guest VA-API API surface.
- `libtva_drm_shim_wayland.so` (DMD v3 wire-protocol shim, libdrm interposer) — retained as a fallback; exercised only if `vainfo` reproduces a concrete socket/memfd failure.
- `libvfs_preload.c` (vfs_*.c split) — abstract socket pass-through, SHM/memfd translation, `<fakefs>/dev/shm` fallback.

**Wire protocol:** DMD v3 (Termux:VA wire protocol) over Unix domain socket + SHM. Abstract socket name `dmd-shm-<codec>` passes through `translate_sockaddr_un` unchanged (no VFS translation). SHM buffers under `<fakefs>/dev/shm` (MOUNT_REWRITE). Fence/sync via `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` implicit sync (same path as TASK-029).

## 4. Phases

**Phase 0 — Guest audit (DONE, 2026-12-07):** recorded above. No source changed.

**Phase 1 — Host daemon implementation (approved, Option 1):** build the `termux-va` (`lfdevs/termux-va`) `daemon` binary for `aarch64-linux-android` with the host NDK (r27c, API 29+) in `/tmp/termux-va-build`; verify `readelf -d` shows only standard Android system libs (`libc.so`, `libmediandk.so`, `liblog.so`, `libm.so`, `libdl.so`); package as `core/proot/src/main/jniLibs/arm64-v8a/lib_termux_va.so`. Add `TermuxVaDaemonManager` (launch on `LD_FAST` session start, socket dir inside `files/fakefs/tmp/termux-va`, guest path `/tmp/termux-va/termux-va.sock`; clean teardown in `SessionCleanupCoordinator.closeAllSessions()`). Export `LIBVA_DRIVER_NAME=termuxva`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl`, `TERMUX_VA_SOCKET=/tmp/termux-va/termux-va.sock` for `LD_FAST` + `FREEDRENO_KGSL` in `EnvironmentGenerator.kt` / `LdFastRunner.kt`. Unit tests + `./gradlew test assembleDebug` green. Do NOT modify `libvfs_preload` unless `vainfo` reproduces a concrete socket/memfd failure; stop after 2 failed attempts per step and report exact output.

**Phase 2 — Guest bridge integration:** verify `libtva_drm_shim_wayland.so` + `termuxva_drv_video.so` wire to the host daemon socket under `LD_FAST` + `DriverMode.FREEDRENO_KGSL`. Install `libva-utils` (`vainfo`) via `pacman -S libva-utils` in guest. Persist `LIBVA_DRIVER_NAME=termuxva`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl` in `ld_fast_launch.sh` + `LdFastRunner.kt` + `EnvironmentGenerator.kt`.

**Phase 3 — On-device verification (Xiaomi Pad 8 `d370854b`):** all acceptance criteria below, via `files/run_ldfast.sh` harness (guest `/usr/bin/bash` only, no rootfs extraction, no NDK).

## 5. Acceptance Criteria

- **AC-01:** Hardware decode + encode for H.264 (AVC), H.265 (HEVC), and VP9 via host `AMediaCodec` daemon — guest `ffmpeg` `-va` transcode lands on Adreno 825 hardware codec engine (not CPU software codec). Evidence: `ffmpeg` log shows VA-API codec selected + hardware engine active.
- **AC-02:** `vainfo` passes under `LD_FAST` with `LIBVA_DRIVER_NAME=termuxva`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl` — prints H.264/HEVC/VP9 decoder + encoder profiles, exits 0. (Requires `libva-utils` installed in guest.)
- **AC-03:** `ffmpeg` VA-API hardware transcode passes on `d370854b` with **lower CPU usage** than software `libx264` — measured via `/proc/<pid>/stat` or `top` CPU% comparison; hardware transcode CPU% < software transcode CPU%.
- **AC-04:** Live browser (Firefox) 1080p60 playback via VA-API without crash/corruption — `firefox` plays a 1080p60 video (H.264) on the live Wayland display, zero `SIGSEGV`/`SIGSYS`/`Tab crashed`, frames render cleanly. (Chromium absent → Firefox is the browser; if Chromium is later installed, re-verify.)
- **AC-05:** Clean daemon teardown on session stop / `closeAllSessions()` — no leaked `AMediaCodec` instances, no stale `dmd-shm-*` sockets, no orphan daemon process. `SessionCleanupCoordinator.closeAllSessions()` purges the daemon socket + terminates the daemon pid. Evidence: logcat shows daemon exit + socket purge.
- **AC-06:** Zero regression on Freedreno KGSL (`DriverMode.FREEDRENO_KGSL`), `LD_FAST` DNS (`getaddrinfo`/`gethostbyname2*` hooks), and audio (`PULSE_SERVER`/`AudioBridgeNative`) — existing paths untouched, `./gradlew test assembleDebug` green across all modules.

## 6. Risks & Mitigations

- **SELinux memfd constraint (TASK-043):** Android denies `open("/proc/self/fd/<memfd>)` → guest codec buffers must use SHM fallback under `<fakefs>/dev/shm` (MOUNT_REWRITE) + `F_GET_SEALS` hook. Mitigation: reuse the existing `vfs_fs_stat.c` SHM hooks; do not introduce a new memfd path.
- **Abstract socket 108-byte guard:** if the `dmd-shm-*` socket name exceeds 108 bytes, `translate_sockaddr_un` falls back to `/proc/self/fd/<dirfd>/<base>`. Mitigation: keep the socket name short (< 108 bytes); the abstract pass-through path (`sun_path[0]=='\0`) avoids translation entirely.
- **libgallium as VA driver:** `termuxva_drv_video.so` → `libgallium-27.0.0-arch1.94.so` is the **real** Mesa `termuxva` VA-API megadriver (Mesa bundles `src/gallium/frontends/va/tva_*` inside libgallium); no guest Mesa rebuild needed. Mitigation: `libtva_drm_shim_wayland.so` is only used as fallback if `vainfo` reproduces a concrete socket/memfd failure; `libvfs_preload` is not modified unless such a failure is reproduced.
- **Chromium absent:** browser AC uses Firefox (present); if Chromium is installed later, re-verify AC-04. Mitigation: record Chromium absence in evidence; re-run when installed.
- **Daemon lifecycle leak:** `AMediaCodec` instances + sockets must not survive `closeAllSessions()`. Mitigation: add the daemon to `SessionCleanupCoordinator` purge list + terminate pid in the two-stage kill (SIGTERM → grace → SIGKILL).
- **Freedreno KGSL regression:** codec bridge must not disturb the shipped `DriverMode.FREEDRENO_KGSL` default or `LD_FAST` DNS/audio hooks. Mitigation: codec toggle is additive (new `StackProfile` field); existing renderer/DNS/audio paths untouched.

## 7. Evidence (Phase 0 audit, 2026-12-07)

- Guest audit commands run via `files/run_ldfast.sh` on `d370854b` (USB):
  - `ls -la /usr/lib/libtva* /usr/lib/libva*` → `libtva_drm_shim_wayland.so` (67,528 B), `libva.so.2.2400.0` + drm/glx/wayland/x11 backends.
  - `ls /usr/lib/dri/ | grep -iE "video|vpa|vcn"` → `termuxva_drv_video.so`, `virtio_gpu_drv_video.so`, `zink_drv_video.so`.
  - `nm -D /usr/lib/libtva_drm_shim_wayland.so` → `drm*` symbols + `dlsym` (libdrm interposer).
  - `ls /usr/bin/vainfo` → **absent** (need `libva-utils`).
  - `ls /usr/bin/ | grep -iE "chrom|firefox|ffmpeg|vlc"` → `ffmpeg`, `firefox` (chromium absent).
  - `ls /opt/` → `alw`, `antigravity-2`, `blender`, `drivers`, `ffmpeg`, `firefox`.
- `libvfs_preload.c` source audit (repo, no device execution):
  - `vfs_net_dns.c` `translate_sockaddr_un`: abstract socket pass-through (`sun_path[0]=='\0` → return 0).
  - `vfs_fs_stat.c` `is_shm_fd` + `F_GET_SEALS`/`F_ADD_SEALS` hooks for `/dev/shm` fds.
  - `vfs_core.c` `/dev/shm` MOUNT_REWRITE → `<fakefs>/dev/shm`.
  - `vfs_fs_stat.c` `shm_open`/`shm_unlink` translation hooks.
- Repo module layout audit (settings.gradle.kts, directory listings): `:app`, `:core:session`, `:core:proot`, `:bridge:wayland`; native dirs `core/proot/native/{alw_vfs, android_dri, ld_fast}`.

No source changed. Planning-only. Ready for implementation approval.

## 8. Evidence (Phase 1 implementation + Phase 3 on-device verification, 2026-12-07)

- **Phase 1 implementation evidence:** [`evidence/phase-1-implementation.md`](evidence/phase-1-implementation.md) — NDK cross-build with host NDK r27d `27.3.13750724` (repo pins `29.0.14206865`; recorded the actual version), `readelf -d` NEEDED = `libmediandk.so`, `liblog.so`, `libandroid.so`, `libdl.so`, `libc.so` (zero Termux `$PREFIX` deps; no `libm.so`, folded into libc), jniLibs packaging (`48200 B` source → APK `lib/arm64-v8a/lib_termux_va.so` `41608 B`), `./gradlew test assembleDebug` **100% green** (229 tasks, 51 test XMLs → 295 tests, 0 failures, 0 errors), `adb install -r` Success on `d370854b` (SDK 36), and the run-as daemon socket test (socket + lock created under `files/fakefs/tmp/termux-va/`).
- **Phase 3 on-device verification evidence:** [`evidence/phase-3-on-device-verification.md`](evidence/phase-3-on-device-verification.md) — device `run_ldfast.sh` path patched to the current install dir + `LD_PRELOAD` extended with `libtva_drm_shim_wayland.so`; guest `libva-utils` (`2.24.0-1`) installed; `vainfo` PASS (exit 0, H.264 ConstrainedBaseline/Main/High VLD+EncSlice, HEVC Main, VP9 Profile 0, AV1 decode, VideoProc); `ffmpeg` HW encode PASS (`speed=0.41x`, 180 frames, `2192KiB`/`2244837 B` file, exit 0) and HW decode PASS (`speed=3.6x`, 180 frames, exit 0); daemon teardown PASS (pid terminated, socket + stale lock purged, dir empty, zero orphans); Firefox 1080p60 (AC-04) noted **pending manual GUI check** on the Pad 8; AC-06 regression gate green.
- **Gates status:** build/test gate 100% green; `vainfo` PASS; `ffmpeg` encode+decode PASS; teardown PASS. AC-03 CPU% comparison and AC-04 Firefox 1080p60 remain pending manual verification before Done. `libvfs_preload` untouched (no concrete socket/memfd failure reproduced in `vainfo`/`ffmpeg` runs).