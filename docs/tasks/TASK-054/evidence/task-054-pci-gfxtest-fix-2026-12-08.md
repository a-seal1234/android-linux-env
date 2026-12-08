# TASK-054 — Round 4: `/proc/bus/pci` FakeFS + libvfs_preload fix implemented, deployed & gfxtest-verified (2026-12-08, Xiaomi Pad 8 `d370854b`, USB)

**Reporter:** OpenCode / local Linux environment. **Mode:** user-directed minimal-fix
implementation (step list: FakeFS staging + `libvfs_preload` `MOUNT_REWRITE` → in-guest
rebuild → Gradle gate → gfxtest verification → live-session check). 2-attempt stop rule
applied to the final "Hw codec no longer blocklisted" confirmation (see §5).

## 1. Code changes (repo)

| File | Change |
|---|---|
| `core/proot/native/ld_fast/vfs_core.c` | New `MOUNT_REWRITE` block: when host `/proc/bus/pci/devices` is unreadable (`faccessat R_OK != 0`, mirroring the synthetic-proc-node pattern), stage `<fakefs>/proc/bus/pci/devices` (mkdirat chain + `openat O_CREAT` 0444 + `fchmodat` 0444) and `add_mount("/proc/bus/pci", <fakefs>/proc/bus/pci, MOUNT_REWRITE)`. Longest-prefix sort (`cmp_mount_desc`, guest_len desc) makes it win over the `/proc` `MOUNT_PASSTHROUGH` entry; conditional on host readability so real PCI data would flow through on real-PCI hardware. |
| `core/proot/.../fakefs/FakeFsManager.kt` | New `procBusPciDir`/`procBusPciDevices` properties; `materialize()` stages the empty world-readable `devices` file (0444: `setReadable(true,false)` + `setWritable(false,false)`, dir r-x for all); `getBindMounts()` adds `BindMount(procBusPciDir, "/proc/bus/pci")` **only when** `hostProcChecker("/proc/bus/pci/devices")` is false (same conditional pattern as the synthetic proc nodes). |
| `FakeFsManagerTest.kt` | Staging assertions (dir/file exist, empty, readable); unreadable-host → `/proc/bus/pci` bind present; readable-host → bind absent. |
| `ProotRunnerTest.kt` | `testFakeFsManagerBindsIncluded`: isolated spawn args end with `:/proc/bus/pci`. |

**`ProotRunner.kt` — no change needed (checked, per instructions):** the bind flows
automatically through `getBindMounts()` into `buildLaunchCommand` (registered after
`defaultPseudoMounts`). **On-device PRoot bind-order probe** (bare `lib_proot.so` via
`linker64`, both orderings `-b /proc` → narrow and narrow → `-b /proc`): staged file
read `cat-rc=0` in both, `/proc/stat` unaffected — PRoot resolves the narrow bind under
the `/proc` pseudo-mount regardless of `-b` registration order. (First probe attempt
failed only because the host-side dir wasn't staged yet: `proot warning: can't sanitize
binding ...: No such file or directory` — staging is a `materialize()` precondition,
which `buildLaunchCommand` guarantees.)

## 2. On-device deployment (device state, non-repo)

- **FakeFS staging:** `files/fakefs/proc/bus/pci/devices` created empty, `-r--r--r--`
  (0444), dir 0755 — for the currently installed APK (its `FakeFsManager` predates the
  code change; staging makes the live device correct without an APK reinstall).
- **Source sync:** device `usr/local/src/ld_fast/` was a stale 2026-12-07 20:38 snapshot
  (`vfs_dri.c`/`vfs_fs_stat.c`/etc. diverged from repo HEAD by 162–600 diff lines —
  TASK-049/050 work). Old dir backed up to `ld_fast.bak-pre-t54-pci`; all 7 current repo
  files pushed (repo native tree was clean at `64f7ed2`, the TASK-050 commit that
  produced the on-device `.so` lineage).
- **Harness repair:** `files/run_ldfast.sh` referenced the dead pre-20:58 APK lib dir
  (`~~Yp4cV2pQa0BIL2Edgqi9Zw==/...`); sed-updated to the current
  (`~~3jddynxXdSgMR0u42LxvfA==/...`) — 3 refs updated, 0 stale. (`files/t50_probe.sh`
  resolves the APK path dynamically from `/proc/*/cmdline` — unaffected.)
- **In-guest rebuild:** `run_ldfast.sh /usr/bin/sh /usr/local/src/ld_fast/build_vfs.sh`
  (guest gcc, `-O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE`, 6 translation units) →
  `BUILD_OK`, `libvfs_preload.new.so` **152,560 B** (+56 B over the 152,504 B
  predecessor; only pre-existing warnings in `vfs_net_dns.c`/`vfs_pty.c`, none from the
  new block).
- **Install:** `cp` backup → `libvfs_preload.so.bak-pre-t54-pci` (152,504 B), then atomic
  `mv` over `/usr/lib/libvfs_preload.so` (rename keeps the old inode mapped for the live
  session; new processes map the new file). 755, `u0_a446`.

## 3. Gates

- **Gradle:** `./gradlew test assembleDebug` → **BUILD SUCCESSFUL in 7s** (all test tasks
  executed incl. `:core:proot:test`, `:app:test`; 2 pre-existing Kotlin nullable-receiver
  warnings in `ProotRunnerTest.kt` L247/L277 — untouched by this change).
- **Local syntax check:** `clang -fsyntax-only -Wall -Wextra vfs_core.c` → RC=0.

## 4. On-device verification (all under the live session env, `d370854b`)

**Guest read probe (new `.so` mapped):** `cat /proc/bus/pci/devices` → **RC=0, empty**
(the rewrite resolves to the staged 0444 file); `/proc/stat`, `/proc/uptime` RC=0
(passthrough intact).

**`gfxtest glx -w` (round-3 harness parity, `WAYLAND_DISPLAY=wayland-1`):**

| Condition | Round 3 (old `.so`) | Round 4 (new `.so`) |
|---|---|---|
| Standalone, bare harness env | RC=1, `pcilib: Cannot open /proc/bus/pci/devices` → `exit_group(1)` before EGL | **RC=0**; zero `pcilib` lines in strace; reaches Wayland connect (bare harness lacks `XDG_RUNTIME_DIR` — harness artifact, session env sets `/tmp/rt`) |
| Standalone, hw env (`MESA_LOADER_DRIVER_OVERRIDE=kgsl GALLIUM_DRIVER=kgsl FD_MESA_DEBUG=sysmem,noubwc MOZ_DRM_DEVICE=/dev/kgsl-3d0`) | never reached EGL | **RC=0** — `DRI_DRIVER=kgsl`, `VENDOR=freedreno`, `RENDERER=Adreno (TM) 825`, `VERSION=OpenGL ES 3.2 Mesa 27.0.0-arch1.94`, `TFP=TRUE`, `TEST_TYPE=EGL` |
| In-process (Firefox probe, `MOZ_GFX_DEBUG=1`) | child trace died at `get_pci_status` | Full trace (captured): `get_pci_status start` → **`get_pci_status finished`** → `wayland_egltest start` → `eglGetDisplay()` → **`eglInitialize() OK`** → `eglGetDisplayDriverName()` → `get_egl_gl_status finished` → **`get_egl_status finished with return: 1`** → `childgltest finished`. Zero `pcilib`/`FEATURE_FAILURE_GLXTEST_FAILED` lines. Firefox RC=124 (stayed up to timeout — healthy). |

**Bonus — vaapi probe standalone** (`gfxtest vaapi -d /dev/kgsl-3d0`, termux-va env):
**`VAAPI_SUPPORTED TRUE`, `VAAPI_HWCODECS 14128`, RC=0.** Bitmask 14128 =
`1<<4|1<<5|1<<8|1<<9|1<<10|1<<12|1<<13` = H264 dec+enc, VP9 dec+enc, AV1 dec,
HEVC dec+enc — matches the TASK-048 termux-va profile list (**VP8 not offered by the
daemon**, so VP8 HW decode stays unavailable regardless of gfxVars).

## 5. Live-session `MOZ_LOG="PlatformDecoderModule:5"` check — result + finding (2 attempts, stop rule applied)

The RDD still logs `Hw codec disabled by gfxVars for AV_CODEC_ID_*` in the headless
probes. **This is NOT the glxtest chain** — Firefox source analysis
(`FFmpegDecoderModule.h` + `widget/gtk/GfxInfo.cpp`, Bug 1831038):

- `Hw codec disabled by gfxVars` is emitted by `FFmpegDecoderModule::Init()` (RDD) when
  `gfxVars::Use{AV1,VP9,VP8,HEVC,H264}HwDecode()` is false.
- Those gfxVars are populated by **`GfxInfo::GetDataVAAPI()`** — a *separate*
  `gfxtest vaapi -d <drm-device>` probe (bitmask → `MCSInfo`/gfxVars routing to RDD) —
  triggered lazily by a `FEATURE_HARDWARE_VIDEO_DECODING` feature query
  (`probeHWDecode = mIsAccelerated && (statusOK || force-enabled pref)`).
- Attempt 1 (headless probe): nothing queries the feature → gfxVars stay at their
  default false → blocklist lines are the *pre-query default state*, independent of
  glxtest. Attempt 2 (`about:support` initial page + `strace -e execve`): only the GL
  probe (`gfxtest glx -f 20 -w`) spawned — **no `gfxtest vaapi` execve in the flow
  window** — same default-state lines. Stopped per the 2-attempt rule.
- `MOZ_ENABLE_VAAPI` **is** compiled into the Arch build (`libxul.so` contains
  `vaapitest`/`VAAPI_SUPPORTED` strings), and the vaapi probe itself works standalone
  (§4). So the remaining red depends on the **real GUI flow** triggering the feature
  query after the GL probe settles (about:support reload / actual video playback →
  media feature query → vaapitest → MCSInfo/gfxVars). That is AC-04 territory
  (user-performed `about:support` check). Expected outcome once triggered: H264/VP9/AV1/
  HEVC supported; **VP8 remains unsupported (daemon does not offer it)**.

Round-3's causal note ("red is NOT an EGL/VA-API failure — it is the PCI pre-check")
stands for the *glxtest* failure mode, but the hw-codec gfxVars gate has this second,
independent vaapi-probe dependency.

## 6. Cleanup & session health

Probe artifacts removed (`fakefs/tmp/ff_t54_probe*`, `t54_ff_strace.log`,
`t54_gfxtest*.strace`); `/data/local/tmp/t54_src_*` removed. Live LD_FAST session
untouched and healthy post-probe: Hyprland (pid 28088) running under `lib_ld_fast.so`
on the current APK path, 9 `lib_ld_fast` processes alive. Observed noise (not part of
this fix): `MESA: error: kgsl_pipe_get_param:109: invalid param id: 14` ×2 during EGL
init — kgsl param query the kernel doesn't support; harmless.

## 7. Status

- Minimal fix: **implemented, deployed, gates green, gfxtest chain verified end-to-end**
  (PCI pre-check passes → EGL initializes on kgsl/Adreno 825 → probe returns success).
- **APK reinstalled 2026-12-08 22:28:04** (user-directed, `adb install -r` Success):
  round-4 build ships the `FakeFsManager`/`ProotRunner` PCI-overlay code path for
  isolated-PROOT spawns. Session tree terminated by the reinstall (usual behavior);
  app relaunched; `run_ldfast.sh` re-pointed at the new lib dir
  (`~~MN6Yr5_DoxjUiXfKABU3ag==/...`); device state persisted (fakefs staging,
  rebuilt `.so`, backups).
- Pending (user-performed / follow-up): AC-04 `about:support` GUI re-check on the
  shipped build (expect green for H264/VP9/AV1/HEVC once the vaapi feature query
  fires; VP8 stays red — termux-va limitation).