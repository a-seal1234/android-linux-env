# TASK-054 — Verification round 2 (2026-12-08 evening, fresh session on new APK)

Device `d370854b`, session launched via app "Launch GUI" on the TASK-054 APK (installed 20:06:25).
Probes via `run-as com.alw.workstation` + `files/t50_probe.sh` + `alw-app-exec` (real isolation path).

## 1. AC-03 / AC-05 — PASS (isolated spawn carries the shim; isolation intact)

Probe `/tmp/ac0305.sh` launched through the real `alw-app-exec` → `app_spawn` path:

- Isolated spawn env now contains **`LD_PRELOAD=/usr/lib/libtva_drm_shim_wayland.so`** (guest path,
  injected by the TASK-054 `ProotRunner` fix) **without any inline LD_PRELOAD in the probe**.
- `vainfo --display drm --device /dev/kgsl-3d0` inside that spawn: **PASS** —
  "Mesa Gallium driver 27.0.0-arch1.94 for Adreno (TM) 825 (termux-va bridge)", full H.264/HEVC/VP9 profile list.
- `ALW_ISOLATED=1` present in the spawn env (set by `ProotAppLauncher`, not by the probe).

AC-05 process forensics (`/tmp/ac05.sh` parent-chain probe):

- Parent of the probe process = `lib_proot.so` (new APK path `~~hOlvpjGvsCOrBc37c_2EuQ==`) with the
  full isolated bind set: `-b /dev/kgsl-3d0`, `-b fakefs/dev/dri:/dev/dri`,
  `-b /dev/dma_heap/system:/dev/dri/renderD128`, turnip store → `/opt/drivers/turnip/active`,
  vfs_db → `/opt/alw/vfs`, `/usr/bin/env -i ALW_ISOLATED=1 …`.
- Note: the isolated PROOT spawn **does** carry the turnip mount + `/dev/dri` — the dangling
  `VK_ICD_FILENAMES` declaration is an LD_FAST-path problem only (confirmed earlier).

## 2. AC-06 — mpv: config loaded, but a SECOND gap found and fixed on-device

- `mpv` with the deployed `~/.config/mpv/mpv.conf` (`hwdec=vaapi-copy`) logged
  `[vd] Looking at hwdec h264-vaapi-copy...` but then **`[vd] Could not create device.`** → software fallback.
- Root cause: mpv's VAAPI hwdec device option is **`--vaapi-device`** (default `/dev/dri/renderD128`),
  not `--hwdec-device`. On this KGSL-only environment the termuxva shim maps `/dev/kgsl-3d0`
  (the file does not exist in the LD_FAST view; `ls /dev/kgsl*` → No such file), while the default
  renderD128 path fails device creation.
  - `mpv --hwdec=vaapi-copy --vaapi-device=/dev/kgsl-3d0`: `[vd] Trying hardware decoding via h264-vaapi-copy` →
    `Using hardware decoding (vaapi-copy)` → `Decoder format: … nv12` (VA surfaces) — **HW decode confirmed**.
  - Default device: `Could not create device` → `yuv420p` software.
- IMPORTANT correction to earlier evidence: the previous session's "mpv --hwdec=vaapi-copy runs clean"
  was a **false negative** — `Could not create device.` is logged at verbose level and the check ran
  without `--msg-level=vd=v`. mpv+VAAPI had never actually worked until `vaapi-device=/dev/kgsl-3d0`.
- Fix deployed on device (non-destructive; file was created by TASK-054 round 1):
  `~/.config/mpv/mpv.conf` now contains `hwdec=vaapi-copy` **and** `vaapi-device=/dev/kgsl-3d0`.
- Bridge health in the fresh session re-confirmed: `vainfo` PASS; `ffmpeg -hwaccel vaapi
  -hwaccel_device /dev/kgsl-3d0 -hwaccel_output_format vaapi` decoded 120 frames (`wrapped_avframe, vaapi`).

## 3. Firefox `about:support` still red — forensics on the user's running instance

The user's desktop-launched Firefox (pid 19451, started 20:18:14) was inspected live:

### 3a. Launch path — the isolation gate bug (NEW finding)

- The user's Firefox tree runs under **`lib_ld_fast.so`** (session LD_FAST), PPID=1 — NOT under
  `lib_proot.so`. Its env carries `ALW_ISOLATED=1` (exported by the wrapper).
- Mechanism: `FIREFOX_SHIM` (and `generateChromiumWrapper`) do
  `export ALW_ISOLATED=1; exec /usr/local/bin/alw-app-exec "$BIN" "$@"`, but `ALW_APP_EXEC_SHIM`'s
  socket gate is `[ -S "$SOCK" ] && [ -z "$ALW_ISOLATED" ]` — the wrapper's premature export makes
  the gate FALSE, so `app_spawn` is **never attempted** and the fallback `exec alw-gui-run` runs the
  app directly in the session. **TASK-040 crash isolation has been silently bypassed for every
  wrapped desktop app since bc7031d (TASK-040 commit).** `ProotAppLauncher` already injects
  `ALW_ISOLATED=1` inside the isolated spawn's `env -i` (its own test asserts this), so the
  wrapper-side export is both harmful and redundant.
- Fix implemented (pending device verification): removed `export ALW_ISOLATED=1` from both wrapper
  delegation blocks; added regression-guard tests (`assertFalse(content.contains("export ALW_ISOLATED=1"))`).

### 3b. Env completeness — main + RDD both correct

- `/proc/19451/environ` (main): `LD_PRELOAD=libvfs_preload.so:libtva_drm_shim_wayland.so` (host paths),
  `LIBVA_DRIVER_NAME=termuxva`, `MOZ_DRM_DEVICE=/dev/kgsl-3d0`, all `TERMUX_VA_*`, `WAYLAND_DISPLAY=wayland-1`,
  `MOZ_DISABLE_*` — complete.
- `/proc/19698/environ` (**RDD Process**, the decoder process): same complete set — the shim and
  termuxva env DO reach the decoder process. Env is NOT the cause of the red.
- The user's instance stderr goes to `/dev/null` (drawer launcher discards it) — no in-vivo glxtest
  output available from it.

### 3c. The red is a gfx-probe (glxtest) failure, not a VA-API failure

- `FEATURE_FAILURE_GLXTEST_FAILED` is emitted by `widget/gtk/GfxInfo.cpp` (the GL/EGL probe);
  libxul contains `glxtest could not use EGL`, `FEATURE_FAILURE_GLXTEST_NO_EGL`, and
  `Failed to get GPU info from glxtest. Fallback to SW rendering! Run with MOZ_GFX_DEBUG=1 env
  variable to get further info.`
- gfxInfo blocklists hardware video decoding when the gfx probe fails → `about:support` Hardware
  Decoding red even though the VA-API bridge itself is healthy.
- The rootfs ships `/usr/lib/firefox/gfxtest` ("Firefox graphics probe utility": `glx [-f fd] [-w]`,
  `vaapi -d <dev>`, `v4l2 -d <dev>`, `vulkan [-d <dev>]`). Manual runs under the session env:
  - `gfxtest vaapi -d /dev/kgsl-3d0` → RC=0, no stdout/stderr (but an invalid device also returns
    RC=0 — RC alone is not a reliable success signal; results appear to travel via fd).
  - `gfxtest glx -w` → **RC=1** on both `wayland-0` and `wayland-1` — suggestive of the EGL probe
    failing, while Hyprland renders fine with the same env. NOT conclusive (standalone-tool RC
    semantics unverified).
- Probe Firefox v2 (isolated PROOT, `MOZ_LOG="Dmabuf:5,PlatformDecoderModule:5"`): Dmabuf feedback
  from the compositor flows (Hyprland advertises dmabuf formats), but the instance stalled during
  first-run profile init (profile fell back to `/tmp/firefox` despite `--profile /tmp/ffprobe-profile`;
  no content process spawned). **Unresolved** — the `MOZ_GFX_DEBUG=1` probe v3 launch was queued when
  the device dropped offline (USB + wireless adb both lost).

### 3d. Open questions for the next device session

1. Re-launch probe v3: fresh `HOME` (no `--profile` quirk) + `MOZ_GFX_DEBUG=1` + stderr capture →
   get the in-process glxtest/EGL failure detail.
2. Determine whether isolated-PROOT Firefox can run at all (content processes under `lib_proot.so`)
   BEFORE shipping the isolation-gate fix — probe v2's stall might be PROOT-specific. If PROOT
   breaks Firefox, the gate fix needs a companion fix first (otherwise desktop Firefox regresses).
3. Compare the user's fallback-path instance vs isolated-PROOT instance for the gfx probe outcome.

## 4. Additional hardening implemented this round (pending verification)

- `FIREFOX_SHIM` LD_PRELOAD dedup: `case ":${LD_PRELOAD:-}:" in` (colon-pad both ends) — the old
  pattern missed a HEAD-of-list entry, duplicating the shim when the wrapper ran inside an isolated
  spawn where `ProotRunner` had already preloaded the guest path (observed in probe v1:
  `LD_PRELOAD=/usr/lib/libtva_drm_shim_wayland.so:/usr/lib/libtva_drm_shim_wayland.so`).
- `SandboxIsolationContributor.extraEnvVars` now also exports `MOZ_WAYLAND_USE_EGL=1` /
  `MOZ_X11_EGL=1` — the FIREFOX_SHIM exports the isolated spawn's `env -i` would otherwise drop
  (inert for non-Firefox apps), keeping isolated-path behavior equivalent to the fallback path.
- Tests: regression guards in `RiceShimGeneratorTest` (no `export ALW_ISOLATED=1` in either wrapper;
  dedup pattern assertion) + `ProotLaunchContributorTest` (new env keys).

## 5. Gates

- `./gradlew :core:proot:test` → BUILD SUCCESSFUL (round-2 edits).
- Full `./gradlew test assembleDebug` → running at time of writing; result recorded in the commit.
- Device verification (AC-03/05 re-run on the gate-fix APK, isolated-PROOT Firefox health,
  MOZ_GFX_DEBUG probe, desktop Firefox relaunch) → **blocked: device offline** (USB + wireless
  adb both disconnected ~20:28 local).