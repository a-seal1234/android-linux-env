# TASK-054 — Diagnosis & fix evidence (2026-12-08, Xiaomi Pad 8 `d370854b`, USB)

**Reporter:** OpenCode / local Linux environment. **Device:** `d370854b` (Snapdragon 8s Gen 4 / Adreno 825, Android 16 / SDK 36, HyperOS 2.0, non-root). All probes via `adb shell run-as com.alw.workstation` + `files/t50_probe.sh` (dynamic APPSO resolution) / `files/run_ldfast.sh` harness. No rootfs extraction, no NDK.

## 1. Reported symptoms

- Desktop-launched Firefox: `about:support` → **Hardware Decoding = Unsupported (red)**.
- Tablet-side `opencode` agent session (running under kitty on the device): reports the hardware video path "cannot be used / cannot be found" — it probe-walked non-existent subsystems.
- `mpv` started without explicit flags never uses the hardware engine.

## 2. Forensics — what was already healthy

- `termux-va` daemon alive: pid 6278 (`lib_termux_va.so`), socket `files/fakefs/tmp/termux-va/termux-va.sock` bound (19:16), stale `.lock` present (expected).
- Live LD_FAST session env (Hyprland pid 6394 + kitty/fish pid 16176, via `/proc/<pid>/environ`): `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl`, `TERMUX_VA_SOCKET=/tmp/termux-va/termux-va.sock`, `LIBVA_DRIVER_NAME=termuxva`, `MOZ_DRM_DEVICE=/dev/kgsl-3d0`, `LD_PRELOAD=libvfs_preload.so:libtva_drm_shim_wayland.so` — **all correct**.
- Bridge functional under LD_FAST: `vainfo --display drm --device /dev/kgsl-3d0` PASS (termux-va bridge, H.264/HEVC/VP9 VLD+EncSlice, AV1 decode); `mpv --hwdec=vaapi-copy /tmp/test1080.mp4` clean (`VO: [gpu-next]` with `WAYLAND_DISPLAY=wayland-1`).
- Firefox wrapper `/usr/local/bin/firefox` works (`--version` → 161.0.1, RC=0). Firefox profile prefs present: `media.hardware-video-decoding.force-enabled=true`, `gfx.webrender.all=true`, `widget.dmabuf.force-enabled=true`, `layers.acceleration.force-enabled=true`.
- Note: the manual device-side wrapper patch from the TASK-048 Phase-3 follow-up (explicit 6 VA-API vars) was **overwritten by app shim re-staging** — the current wrapper is the repo `FIREFOX_SHIM` (relies on env inheritance + shim append). The repo version is sufficient for direct LD_FAST runs; the red decode had a different root cause (below).

## 3. Root cause — isolated PROOT spawn drops the shim preload

Desktop launch path: `.desktop` (`Exec=/usr/local/bin/firefox`) → `FIREFOX_SHIM` wrapper (exports MOZ_* + appends `libtva_drm_shim_wayland.so` to `LD_PRELOAD`) → `alw-app-exec` → `app_spawn` over `alw-host.sock` → `ProotAppLauncher.spawnApp()` → `ProotRunner.buildLaunchCommand()` → target runs under `/usr/bin/env -i` + `EnvironmentGenerator` env.

`ProotRunner` never sets `LD_PRELOAD` (unlike `LdFastRunner`, TASK-048 Phase 4), and `SandboxIsolationContributor` only sets `MOZ_DISABLE_*`. The wrapper's `LD_PRELOAD` export is lost in the `env -i` rebuild → isolated Firefox has no shim → guest libdrm/VA-API cannot reach the termux-va daemon.

### On-device A/B proof (isolated spawn via `alw-app-exec`)

Probe script (`fakefs/tmp/vaspawn.sh`, removed after test) run through the real `alw-app-exec` → `app_spawn` isolation path:

| Condition (same isolated spawn, same env) | Result |
|---|---|
| `vainfo --display drm --device /dev/kgsl-3d0` as-is | ❌ `Failed to a DRM display for the given device` |
| Same + inline `LD_PRELOAD=/usr/lib/libtva_drm_shim_wayland.so` | ✅ PASS — VA-API 1.24, "Mesa Gallium driver 27.0.0-arch1.94 for Adreno (TM) 825 (termux-va bridge)", full profile list |

→ The shim preload is the single differentiator; the isolated PROOT spawn path is the only gap.

## 4. Tablet-side opencode forensics

- Process tree: kitty (15857) → fish (16176) → `lib_proot.so -0 -r <rootfs> -b /proc -b /dev -b /sys -b …shm/tmp/run/resolv/hosts… /usr/bin/opencode` (24829) → opencode (24830) → `opencode serve --service` (24861).
- `/proc/24830/environ`: has `TERMUX_VA_*`, `LIBVA_DRIVER_NAME`, `MOZ_DRM_DEVICE`, `VK_ICD_FILENAMES` (inherited from the LD_FAST session) but **no `LD_PRELOAD`** (PROOT strips/never had it) and the spawn carries **no turnip driver mount** and no `/dev/dri`.
- `~/.local/share/opencode/log/opencode.log` (19:39–19:52 local): the agent ran `command -v vulkaninfo vkcube`, `mpv --hwdec=vulkan-copy/--hwdec=vulkan`, `find / -iname '*turnip*'`, `ls /dev/video*`, `strings libvfs_preload.so | grep v4l2`, `ffmpeg -decoders | grep mediacodec`, and ~6 `vainfo` variants with different flags/env — all in a spawn lacking the shim, so every VA-API probe failed and every Vulkan/V4L2/mediacodec probe found nothing.
- Conclusion: correct guest HW-video path is **VA-API/termuxva only** (not Vulkan/V4L2/AMediaCodec-direct); probes must preload the shim or run under the LD_FAST harness.

## 5. mpv findings

- mpv built-in default is `hwdec=no` → plain `mpv file.mp4` never touches the Adreno engine (expected upstream behavior, not a bug).
- Without `WAYLAND_DISPLAY` set, mpv's wayland VO defaults to `wayland-0` (the bridge), which does not implement `zxdg_output_manager_v1` (grep-confirmed absent in `bridge/wayland`) → VO disabled → legacy `sdl` fallback; `gpu-next` Vulkan attempts fail because `VK_ICD_FILENAMES` points at `/opt/drivers/turnip/active/freedreno_icd.aarch64.json`, which **does not exist under LD_FAST** (the turnip store is bind-mounted only on the PROOT path, `ProotRunner.kt` §7; rootfs `/opt/drivers/turnip/` is empty) — recorded as a **follow-up** (dangling Vulkan declaration under LD_FAST), not fixed in this task.
- With the session env (`WAYLAND_DISPLAY=wayland-1` via Hyprland) + `--hwdec=vaapi-copy`: clean run, `VO: [gpu-next]`, no errors.

## 6. Fix landed

1. **`core/proot/.../ProotRunner.kt`** (`buildLaunchCommand`, after the contributors pipeline): when `executionBackend == LD_FAST` && `driverMode == FREEDRENO_KGSL` && `usr/lib/libtva_drm_shim_wayland.so` exists in the rootfs, append the guest-visible path `/usr/lib/libtva_drm_shim_wayland.so` to `LD_PRELOAD` (deduplicated). Mirrors the `LdFastRunner` TASK-048 Phase-4 block; guest path because the isolated process runs under PRoot. Crash isolation untouched.
2. **`core/proot/src/test/.../ProotRunnerTest.kt`**: `testIsolatedSpawnPreloadsTermuxVaShimForLdFastKgsl` (LD_FAST+FREEDRENO+shim present → preload wired) and `testIsolatedSpawnSkipsTermuxVaShimWhenAbsentOrBackendMismatch` (shim absent → no entry; PROOT backend → no entry).
3. **Device guest `~/.config/mpv/mpv.conf`** (file was absent; created, non-destructive): `hwdec=vaapi-copy` + comment. Verified live: `mpv --frames=10 /tmp/test1080.mp4` (config enabled, no `--hwdec` flag) logs `[vd] Looking at hwdec h264-vaapi-copy...`.

## 7. Gates

- `./gradlew test assembleDebug` → **BUILD SUCCESSFUL in 12s** (229 actionable tasks: 34 executed, 195 up-to-date), all unit tests green including the 2 new ones.
- `adb install -r app-debug.apk` → **Success** (2026-12-08 20:06:25, codePath `/data/app/~~hOlvpjGvsCOrBc37c_2EuQ==/com.alw.workstation-qFISru6xla1Qz2gEPfzbbw==`).
- **Side effect:** the reinstall restarted the app process, which terminated the previous live session tree (Hyprland, kitty, tablet-side opencode). Tablet opencode state is persisted under `~/.local/share/opencode/` (`opencode.db`, `repos/`) and can be resumed from the opencode TUI. The guest `mpv.conf` and rootfs state survived (rootfs is untouched by APK reinstall).
- User constraint honored: **no `ALW_ISOLATED=1` bypass added** — crash isolation (TASK-040) remains the active path; the fix only adds one env entry inside the isolated spawn.

## 8. Pending verification (requires a fresh session launch on the new APK)

- **AC-03:** vaspawn-style probe through `alw-app-exec` → `vainfo` PASS **without** inline `LD_PRELOAD`.
- **AC-04:** desktop Firefox `about:support` Hardware Decoding supported (manual GUI check).
- **AC-05:** `alw-app-exec` still delegates via `app_spawn`; isolated apps still run under `lib_proot.so`.
- **AC-06:** plain `mpv` in the fresh session uses `vaapi-copy` (config already verified against the live rootfs; re-confirm in the new session).
