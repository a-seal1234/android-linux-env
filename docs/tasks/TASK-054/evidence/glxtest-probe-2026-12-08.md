# TASK-054 — Round 3: live-LD_FAST glxtest probe (2026-12-08, Xiaomi Pad 8 `d370854b`, USB)

**Reporter:** OpenCode / local Linux environment. **Mode:** user-directed read-only diagnosis
(no APK install/reinstall, no repo source changes, no `e71a230` build action). Live LD_FAST
session (launched 20:58:35 on the installed APK, `lastUpdateTime 2026-12-08 20:58:01`) untouched
throughout; session health re-verified post-probe (10 × `lib_ld_fast.so` processes alive).

**Harness:** `files/t50_probe.sh` (LD_FAST env shape) for the in-browser probe;
`/usr/lib/firefox/gfxtest` standalone + guest `strace` for the syscall-level trace.
Clean temp profile `/tmp/ff_glx_probe` (pre-created; see profile-quirk note below).

## 1. In-process probe (F1/F2) — exact captured lines

Launch: `/usr/lib/firefox/firefox --profile /tmp/ff_glx_probe --no-remote` under the live
LD_FAST session env + `WAYLAND_DISPLAY=wayland-1`, wrapper-parity env
(`MOZ_DISABLE_*_SANDBOX=1`, `MOZ_ENABLE_WAYLAND=1`, `MOZ_WAYLAND_USE_EGL=1`, `MOZ_X11_EGL=1`,
`MOZ_DRM_DEVICE=/dev/kgsl-3d0`, `TERMUX_VA_*`, `LIBVA_DRIVER_NAME=termuxva`,
`MESA_LOADER_DRIVER_OVERRIDE=kgsl`, `GALLIUM_DRIVER=kgsl`, `FD_MESA_DEBUG=sysmem,noubwc`),
with **`MOZ_GFX_DEBUG=1`** and **`MOZ_LOG="Dmabuf:5,PlatformDecoderModule:5"`**.
F1: 15 s bound; F2: 40 s bound (both ended by timeout, RC=124 — Firefox stayed up).

glxtest child trace (identical in F1 and F2 — F2 log lines 69–71):

```
GLX_TEST: childgltest start
GLX_TEST: get_pci_status start
pcilib: Cannot open /proc/bus/pci/devices
```

…then **silence** — no probe completion line, no explicit failure line, for the full 40 s.
Dmabuf side is healthy (Hyprland feedback: ~30 formats + `EnsureBasicFormat` additions —
matching round-2 observation). Rendering fallback visible in the same logs: **631
`SHMBufSurface` lines, 0 dmabuf surfaces** (wl_shm-only presentation).

Decoder side (RDD process, spawned this round — see §4) with `PlatformDecoderModule:5`:

```
[RDD 18225: Main Thread]: D/PlatformDecoderModule PDMInitializer, Init PDMs in RDD process
[RDD 18225: Main Thread]: D/PlatformDecoderModule Hw codec disabled by gfxVars for AV_CODEC_ID_AV1
[RDD 18225: Main Thread]: D/PlatformDecoderModule Hw codec disabled by gfxVars for AV_CODEC_ID_VP9
[RDD 18225: Main Thread]: D/PlatformDecoderModule Hw codec disabled by gfxVars for AV_CODEC_ID_VP8
[RDD 18225: Main Thread]: D/PlatformDecoderModule Hw codec disabled by gfxVars for AV_CODEC_ID_HEVC
[RDD 18225: Main Thread]: D/PlatformDecoderModule Hw codec disabled by gfxVars for AV_CODEC_ID_H264
...
[RDD 18225: Main Thread]: D/PlatformDecoderModule PDMInitializer, RDD PDM order:
[RDD 18225: Main Thread]: D/PlatformDecoderModule PDMInitializer, 0: FFmpeg(FFVPX)
[RDD 18225: Main Thread]: D/PlatformDecoderModule PDMInitializer, 1: FFmpeg(OS library)
```

→ **`Hw codec disabled by gfxVars for AV_CODEC_ID_*` (all five codecs) is the direct
downstream effect of the failed gfx probe** — this is the line that turns `about:support`
Hardware Decoding red even though the VA-API/termux-va bridge itself is healthy.

## 2. Standalone `gfxtest` + strace — the exact failure point

`gfxtest glx -w` standalone (session env, `WAYLAND_DISPLAY=wayland-1`): **exits immediately
with RC=1** (no timeout trigger → not a hang; zero output in standalone mode — results travel
via fd, per round-2 note). `-f 1` variant: RC=1, empty output.

Guest `strace -f` of `gfxtest glx -w` (802 lines; tail = the whole story):

```
28825 faccessat(AT_FDCWD, "/sys/bus/pci", R_OK)               = -1 EACCES (Permission denied)
28825 faccessat(AT_FDCWD, "/proc/bus/pci", R_OK)              = 0
28825 openat(AT_FDCWD, "/proc/bus/pci/devices", O_RDONLY)     = -1 EACCES (Permission denied)
28825 write(2, "pcilib: ", 8)                                 = 8
28825 write(2, "Cannot open /proc/bus/pci/device"..., 33)     = 33
28825 write(2, "\n", 1)                                       = 1
28825 exit_group(1)                                           = ?
28825 +++ exited with 1 +++
```

Host PCI nodes (app-domain view): `/proc/bus/pci` dir accessible (`dr-xr-xr-x root`), but
`/proc/bus/pci/devices` open → **EACCES**; `/sys/bus/pci/devices` list → **Permission denied**
(root-owned; SELinux/DAC for the app domain). This is a PCI-less SoC (GPU on platform/KGSL
bus) — there are no real PCI devices to read anyway.

**Zero EGL/DRM/KGSL syscalls in the entire trace** (only library loads: `libvfs_preload.so`,
`libtva_drm_shim_wayland.so`, `libudev.so.1`, `libwayland-egl.so.1`). The probe **never
reaches the EGL stage**: gfxtest's `get_pci_status` pre-check treats "PCI unreadable" as
fatal and exits 1 before any EGL/DRM attempt.

## 3. Root cause chain (complete)

1. `gfxtest glx` child starts → `get_pci_status` → pciutils cannot read PCI
   (`/sys/bus/pci` EACCES, `/proc/bus/pci/devices` EACCES) → prints
   `pcilib: Cannot open /proc/bus/pci/devices` → **`exit_group(1)`**.
2. Parent gfxInfo gets probe failure → `FEATURE_FAILURE_GLXTEST_FAILED` → gfxVars blocklist.
3. Blocklist effects observed live: all `AV_CODEC_ID_*` hardware codecs disabled in RDD
   (`Hw codec disabled by gfxVars`) → `about:support` Hardware Decoding red; renderer
   falls back to wl_shm (`SHMBufSurface`, 0 dmabuf surfaces).
4. **The red is NOT an EGL/GPU failure** (Hyprland + the shim render fine under the same
   env; `vainfo`/mpv/ffmpeg VA-API paths PASS) and NOT a VA-API failure — it is the
   PCI-blocklist pre-check aborting in the unprivileged app domain on a PCI-less SoC.

## 4. Round-2 open questions resolved

- **Probe v2 stall / "no content process":** resolved — it was the `--profile` quirk
  (§5). With the profile dir pre-created, F2 spawned RDD (pid 18225) and ran fully;
  the browser did NOT stall.
- **"In-process glxtest/EGL failure detail":** captured — §1 (trace lines) + §2 (strace:
  abort at the PCI pre-check, EGL never attempted).

## 5. Profile-quirk note

`--profile /tmp/ff_glx_probe` on a **non-existent** dir is silently ignored — Firefox falls
back to `/tmp/firefox` (F1; observed `.parentlock` created there). Pre-creating the profile
directory makes `--profile` work (F2). Probe artifacts (`/tmp/firefox` fallback dir) were
transient and are gone; `/tmp/ff_glx_probe` removed in cleanup.

## 6. Proposed minimal fixes (not implemented — read-only mandate)

1. **Primary (libvfs_preload, small):** add a `MOUNT_REWRITE` for `/proc/bus/pci` → a staged
   FakeFS dir containing an **empty, world-readable `devices` file (0444)**. Mount matching is
   longest-prefix-first (`vfs_core.c` `cmp_mount_desc`), so `/proc/bus/pci` wins over the
   `/proc` `MOUNT_PASSTHROUGH` entry. Effect: gfxtest's PCI pre-check reads "no PCI bus"
   (graceful, like a PCI-less desktop) instead of EACCES-fatal → proceeds to the EGL probe.
   Honest on this hardware: the SoC has no real PCI devices. Verify on next device run whether
   the EGL probe then passes on kgsl (unknown until reached — the probe never got there).
2. **Check the same path for the isolated-PROOT spawn:** the isolated spawn bind-mounts
   `/proc` too — if the rewrite lands in `libvfs_preload` only, the PROOT path needs the
   equivalent (proot bind or a staged empty `devices` file) for desktop-launched Firefox
   (which now goes through isolation on the gate-fix APK — see TASKS.md note).
3. **Pref-level angle (secondary):** the user profile already carries
   `media.hardware-video-decoding.force-enabled=true` / `gfx.webrender.all=true` yet stays
   red — suggests the probe failure dominates those prefs for the decode-status report;
   worth one `about:support` re-check after fix (1) before chasing pref workarounds.

## 7. Cleanup verification

`/tmp/ff_glx_probe` (+ `oc_test`, `oc_host`, `t55_oc_*`, `t55_*.sh`, probe logs/strace file)
removed; `files/fakefs/tmp/opencode` (agent runtime dir, pre-existing) untouched; no stray
firefox/gfxtest/strace processes; live LD_FAST session verified healthy post-probe.