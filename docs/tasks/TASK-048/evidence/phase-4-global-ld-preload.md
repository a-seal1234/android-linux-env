# TASK-048 Phase 4 — Global LD_PRELOAD shim for all LD_FAST guest apps

**Date:** 2026-12-07. **Device:** Xiaomi Pad 8 (`d370854b`, USB). **Build:** `assembleDebug` after Phase 3.

## Change summary

- `LdFastRunner.kt`: for `LD_FAST` + `FREEDRENO_KGSL`, appends
  `${rootfsDir}/usr/lib/libtva_drm_shim_wayland.so` to `LD_PRELOAD` **strictly after**
  `libvfs_preload.so` (which stays FIRST), only when the file exists on disk, appended
  exactly once. Also exports `MOZ_DRM_DEVICE=/dev/kgsl-3d0` alongside the `TERMUX_VA_*`
  block. All `LD_FAST` guest apps (ffmpeg, mpv, kdenlive, firefox, obs, vlc) inherit the
  interposer without manual `LD_PRELOAD`.
- `EnvironmentGenerator.kt`: exports `MOZ_DRM_DEVICE=/dev/kgsl-3d0` next to the existing
  `TERMUX_VA_*` exports (LD_FAST + FREEDRENO_KGSL only).
- `RiceShimGenerator.kt` (`FIREFOX_SHIM`): unchanged — its idempotent guard
  (`case "${LD_PRELOAD}:" in *:"$SHIM":*`) prevents duplicating the shim now that
  LdFastRunner preloads it globally.

## Tests & build

- `./gradlew test assembleDebug` — **BUILD SUCCESSFUL** (all unit tests green).
- New/updated tests: `LdFastRunnerTest.tvaShimAppendedToLdPreloadStrictlyAfterVfsPreloadWhenPresent`,
  `LdFastRunnerTest.tvaShimNotAppendedToLdPreloadWhenFileMissing`, MOZ_DRM_DEVICE assertions in
  `termuxVaCodecBridgeEnvExportedForLdFastKgsl`, `EnvironmentGeneratorTest.testTermuxVaCodecBridgeEnvForLdFastKgsl`,
  and `testTermuxVaEnvAbsentForProotBackend` (null).
- `adb -s d370854b install -r app-debug.apk` — **Success** (new install path
  `~~D6IFOfke_S09Ary5VY1zrg==/com.alw.workstation-AdGTMbDxlNJc4qc0-a_ybA==`; harness
  `files/run_ldfast.sh` repatched to the new path).

## Safety check — Hyprland / Freedreno KGSL vs global LD_PRELOAD

1. **eglinfo** (harness `run_ldfast.sh`, global `LD_PRELOAD=libvfs_preload.so:libtva_drm_shim_wayland.so`,
   KGSL env set): GBM platform initializes — `EGL driver name: kgsl`,
   `OpenGL core profile renderer: Adreno (TM) 825`, vendor freedreno. No crash, no LD_PRELOAD errors.
2. **Manual harness Hyprland launch** (`start-hyprland -- --i-am-really-stupid`) failed at
   `CBackend::create()` **with and without** the shim in `LD_PRELOAD` (A/B control identical,
   also headless backend) → failure is harness-environment-specific (stale `wayland-0`
   bridge socket from the pre-reinstall app instance), **not** the shim.
3. **Live app session** (restarted app on the new APK, tapped *Launch GUI*): session tree
   stable (app → `lib_ld_fast.so` session wrapper → Hyprland + dbus/pipewire children;
   `lib_termux_va.so` daemon alive). Verified via `/proc/<pid>/environ` on the Hyprland
   wrapper and a child app process:
   `LD_PRELOAD=<rootfs>/usr/lib/libvfs_preload.so:<rootfs>/usr/lib/libtva_drm_shim_wayland.so`
   (shim strictly after vfs preload) and `MOZ_DRM_DEVICE=/dev/kgsl-3d0`. Fresh
   `wayland-1` socket + `hyprland.lock` held; 0 error lines in the session Hyprland log;
   no FATAL/SIGSEGV/SIGABRT in logcat.

**Verdict: PASS.** Global `LD_PRELOAD` with the termuxva shim does not break Hyprland /
Freedreno KGSL startup; no fallback to child-app-only injection was needed.

## Cleanup

Device test logs (`tmp_hypr_*.log`, `run_ldfast_noshim.sh`) removed via `run-as rm`.