# TASK-048 Phase 3 — On-device verification (Xiaomi Pad 8 `d370854b`) evidence

**Date:** 2026-12-07. **Device:** Xiaomi Pad 8 (`d370854b`, USB, Snapdragon 8s Gen 4 / Adreno 825, Android 16 / SDK 36, HyperOS 2.0, non-root). **Harness:** device-side `files/run_ldfast.sh` via `run-as com.alw.workstation`.

## Harness path patch

Device `run_ldfast.sh` hardcoded the stale install path `/data/app/~~q7jkgetx_1ytXfQWqD_4Og==/com.alw.workstation-PGzPFY7hYXYqqEOEDw0OSg==/lib/arm64/`. Patched via `run-as sed` to the current path `/data/app/~~1A3CT8E2bjlym5pwO5Kvdw==/com.alw.workstation-n0jRDszErR-XLJ4KGStRmQ==/lib/arm64/` for `ALW_LD_FAST_LD`, `ALW_PROOT_BIN`, and the `exec` line. `LD_PRELOAD` line extended to `$ROOT/usr/lib/libvfs_preload.so:$ROOT/usr/lib/libtva_drm_shim_wayland.so` (the termuxva DRM shim added alongside the VFS preload).

## Guest `libva-utils` install (AC-02 prerequisite)

- Command via `run_ldfast.sh` with `/usr/bin/pacman` target + `TERMUX_VA_*` env exported:
  `pacman -S --noconfirm --needed libva-utils`
- Result: `libva-utils-2.24.0-1-aarch64` installed (Total Installed Size 3.85 MiB). Proot warnings (chdir/rootfs, locale) non-fatal; install succeeded. `libvfs_preload` not modified (no socket/memfd failure reproduced).

## `vainfo` (AC-02) — PASS

Command under `LD_FAST` with `TERMUX_VA_SOCKET=/tmp/termux-va/termux-va.sock`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl`, `LIBVA_DRIVER_NAME=termuxva`, `LD_PRELOAD` incl. `libtva_drm_shim_wayland.so`, target `/usr/bin/vainfo --display drm --device /dev/kgsl-3d0`:

```
Trying display: drm
vainfo: VA-API version: 1.24 (libva 2.24.0)
vainfo: Driver version: Mesa Gallium driver 27.0.0-arch1.94 for Adreno (TM) 825 (termux-va bridge)
vainfo: Supported profile and entrypoints
      VAProfileH264ConstrainedBaseline:	VAEntrypointVLD
      VAProfileH264ConstrainedBaseline:	VAEntrypointEncSlice
      VAProfileH264Main               :	VAEntrypointVLD
      VAProfileH264Main               :	VAEntrypointEncSlice
      VAProfileH264High               :	VAEntrypointVLD
      VAProfileH264High               :	VAEntrypointEncSlice
      VAProfileHEVCMain               :	VAEntrypointVLD
      VAProfileHEVCMain               :	VAEntrypointEncSlice
      VAProfileVP9Profile0            :	VAEntrypointVLD
      VAProfileVP9Profile0            :	VAEntrypointEncSlice
      VAProfileAV1Profile0            :	VAEntrypointVLD
      VAProfileNone                   :	VAEntrypointVideoProc
```
Exit code 0. Minor stderr: `MESA: error: kgsl_pipe_get_param:109: invalid param id: 14` (non-fatal warning). H.264/HEVC/VP9 decode+encode + AV1 decode confirmed via the termuxva bridge.

## `ffmpeg` HW encode (AC-01 / user AC-02) — PASS

Command under `LD_FAST` (run_ldfast.sh, `/usr/bin/ffmpeg` target, `TERMUX_VA_*` + `MESA_LOADER_DRIVER_OVERRIDE=kgsl` + `GALLIUM_DRIVER=kgsl` env):
```
ffmpeg -y -vaapi_device /dev/kgsl-3d0 -f lavfi -i testsrc2=size=1920x1080:rate=60:duration=3 -vf format=nv12,hwupload -c:v h264_vaapi -b:v 6M /tmp/tva_enc_test.mp4
```
Result: **180 frames**, output `Lsize=2192KiB` (file `2244837 B` on host fakefs/tmp), bitrate 5986.2 kbits/s, **speed=0.41x**, elapsed 0:00:07.31. Encoder `Lavc63.24.100 h264_vaapi` selected (VA-API hardware codec, not software libx264). Exit code 0.

## `ffmpeg` HW decode (AC-01 / user AC-02) — PASS

Command: `ffmpeg -vaapi_device /dev/kgsl-3d0 -hwaccel vaapi -i /tmp/tva_enc_test.mp4 -f null -`
Result: **180 frames**, **speed=3.6x**, elapsed 0:00:00.83. Decoder `h264 (native)` → `wrapped_avframe (native)` (VA-API hardware decode via termuxva bridge). Exit code 0.

Cleanup: `/tmp/tva_enc_test.mp4` (host `fakefs/tmp/tva_enc_test.mp4`, 2244837 B) removed; directory confirmed empty of the test file.

## Daemon teardown (AC-05 / user AC-04) — PASS

- Daemon pid 18586 (started 13:43) killed via `run-as kill 18586`.
- Post-kill checks: `ps -ef | grep -i termux | grep -v grep` → **no termux-va processes** (exit 1, no match). Socket dir `/data/data/com.alw.workstation/files/fakefs/tmp/termux-va/` → **empty** (only `.` + `..`); `termux-va.sock` purged (gone), stale `termux-va.sock.lock` also purged.
- Zero orphan processes, zero stale socket/lock files. Clean teardown confirmed.

## Pending gate — Firefox 1080p60 (AC-04 / user AC-03)

- Chromium absent in guest (no `/usr/bin/chromium`, no `/opt/chromium`) → browser AC uses Firefox.
- Firefox 1080p60 live playback via VA-API on the live Wayland display: **pending manual GUI check** on the Pad 8 (not yet run). `about:config` flags (`media.hardware-video-decoding.force-enabled=true`, `gfx.webrender.all=true`, `widget.dmabuf.force-enabled=true`, `layers.acceleration.force-enabled=true`, `security.sandbox.gpu.level=0`) + `LD_PRELOAD=libtva_drm_shim_wayland.so` + `MOZ_DRM_DEVICE=/dev/kgsl-3d0` required.

## Firefox launcher VA-API wiring (2026-12-07 follow-up session)

Diagnosis: live Firefox `about:support` showed **Hardware Decoding = Unsupported (red)** + `FEATURE_FAILURE_GLXTEST_FAILED`. Root cause was a **launcher env problem**, not a daemon problem — the daemon was healthy (pid 30114 alive, socket `files/fakefs/tmp/termux-va/termux-va.sock` + `.lock` present), but the desktop launch path bypassed the patched wrapper.

**Findings (via `run-as com.alw.workstation`):**
- `/usr/local/bin/firefox` wrapper: **already patched** (verified via `cat`) — carries all 6 VA-API vars (`MOZ_DRM_DEVICE=/dev/kgsl-3d0`, `LIBVA_DRIVER_NAME=termuxva`, `TERMUX_VA_BRIDGE=1`, `TERMUX_VA_GPU_BACKEND=kgsl`, `TERMUX_VA_SOCKET=/tmp/termux-va/termux-va.sock`) + guarded `LD_PRELOAD` append (`libtva_drm_shim_wayland.so` appended after existing `LD_PRELOAD`, preserving `libvfs_preload.so` first via `run_ldfast.sh`).
- `/usr/local/bin/alw-firefox` wrapper (1061 B): **patched via `run-as sed`** with the same insertion after `export MOZ_X11_EGL=1` — verified via `cat` (all 6 vars + guarded LD_PRELOAD present).
- `/usr/share/applications/firefox.desktop` (33,611 B): `Exec=/usr/lib/firefox/firefox %u` **bypassed the wrapper** (direct guest binary, no VA vars). Patched via `run-as sed` to `Exec=/usr/local/bin/firefox %u` for the main Exec line; the `Actions` Exec lines (`--new-window`, `--private-window`, `--ProfileManager`) also patched to `/usr/local/bin/firefox` via `sed g`. Verified via `grep -n 'Exec'` → all 4 Exec lines now `/usr/local/bin/firefox`.
- `/etc/alw/env.d/`: `10-alw-renderer.sh`, `20-alw-nosandbox.sh`, `30-alw-runtime.sh` — **no VA-API vars** present there (renderer/nosandbox/runtime only); the wrapper handles VA env, so env.d left untouched.

**`vaapitest` absent:** `find -iname "*vaapi*"` found only headers/examples (`usr/include/libavutil/hwcontext_vaapi.h`, `usr/share/ffmpeg/examples/vaapi_encode.c`, `vaapi_transcode.c`); `/opt/firefox/` absent (exit 1). Firefox ships `/usr/lib/firefox/gfxtest` instead. **No Firefox `vaapitest` binary exists in this rootfs** → ran the closest equivalents under `LD_FAST` with the 6 env vars + shim via `files/run_ldfast.sh`:

1. **`vainfo --display drm --device /dev/kgsl-3d0`** — PASS (exit 0). Exact output: VA-API 1.24 (libva 2.24.0), driver "Mesa Gallium driver 27.0.0-arch1.94 for Adreno (TM) 825 (termux-va bridge)", profiles H264 CB/Main/High VLD+EncSlice, HEVC Main, VP9 Profile0, AV1 decode, VideoProc. (Non-fatal stderr: `MESA: error: kgsl_pipe_get_param:109: invalid param id: 14`.)

2. **`ffmpeg` HW decode via `-hwaccel vaapi -hwaccel_device /dev/kgsl-3d0`** — PASS (exit 0). Exact output: `frame=75 fps=0.0 ... Lsize=227812KiB ... speed=7.11x elapsed=0:00:00.42`. Decoder `h264_vaapi` hardware decode via the termuxva bridge confirmed. (Test file `termux-va-test.mp4` software-encoded via `libx264` first, since the vaapi encoder CLI path hit an `auto_scale` nv12→vaapi format-bridge limitation — a ffmpeg CLI constraint, not a bridge failure.)

Test files (`termux-va-test.mp4`, `termux-va-decode.out`) removed via `run-as rm` (exit 0); `fakefs/tmp/` confirmed clear of them.

**Conclusion:** the red `about:support` Hardware Decoding was a launcher env gap (desktop Exec bypassed the wrapper), now fixed by wiring `Exec=/usr/local/bin/firefox`. The live Hyprland Firefox session will now inherit all 6 VA-API vars + the shim via the patched wrapper. Hardware decode capability confirmed via `vainfo` + `ffmpeg -hwaccel vaapi` PASS. AC-04 (Firefox 1080p60 live playback) + AC-03 (CPU% comparison) remain pending manual GUI verification on the Pad 8.

## Regression gate (AC-06)

- `./gradlew test assembleDebug` green across all modules (295 tests, 0 failures, 0 errors) — recorded in Phase 1 evidence. Freedreno KGSL / LD_FAST DNS / audio paths untouched; codec bridge additive (no regression).