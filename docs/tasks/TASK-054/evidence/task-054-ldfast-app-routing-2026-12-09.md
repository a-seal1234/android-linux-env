# TASK-054 Round 6 — LD_FAST App Routing + Dangling Vulkan ICD Fix (2026-12-09)

**Owner / harness:** OpenCode / local Linux environment + `adb` wireless (Tailscale `100.78.140.111:44549`, Xiaomi Pad 8 `25097RP43G` / yupei, Android 16).
**Branch:** `main`. **Gates:** `./gradlew test assembleDebug` → **BUILD SUCCESSFUL in 20s** (229 actionable tasks: 45 executed, 184 up-to-date), 0 failures across all modules; `app-debug.apk` reinstalled via `adb install -r` → **Success**.

## User direction (2026-12-09)

> Before committing TASK-054, make sure all desktop apps stay on **LD_FAST** whenever
> `executionBackend == LD_FAST` (do NOT force Firefox/Chromium/Electron into slow PRoot
> `app_spawn` when LD_FAST is active — keep PRoot `app_spawn` isolation strictly for
> `ExecutionBackend.PROOT` profiles). Also fix dangling `VK_ICD_FILENAMES` /
> `VK_DRIVER_FILES` under LD_FAST: point to an existing Turnip ICD (fall back to
> `/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json` when
> `/opt/drivers/turnip/active/freedreno_icd.aarch64.json` is absent).

This refines the 2026-12-08 crash-isolation constraint: TASK-040 PRoot `app_spawn`
isolation **remains enabled and functional for `ExecutionBackend.PROOT` profiles**;
under an LD_FAST session the wrapped apps instead exec inside the current session
tree (inherited `libvfs_preload.so` + ld_fast router = fast path).

## On-device probe facts (read-only, `run-as com.alw.workstation`)

| Probe | Result |
|---|---|
| Active profile `files/arch-xiaomi-pad-8.json` | `executionBackend: "ld_fast"`, `driverMode: "freedreno_kgsl"` |
| `files/rootfs/archlinux-default/opt/drivers/turnip/active/` | **empty** (`drwx------ 2`, only `.`/`..`) — the store is bind-mounted only on the PROOT path (`ProotRunner` §7), so the exported ICD declaration dangles under LD_FAST |
| `files/rootfs/archlinux-default/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json` | **exists** (180 B; `library_path: /usr/lib/libvulkan_freedreno.so`) |
| `files/rootfs/archlinux-default/usr/lib/libvulkan_freedreno.so` | **exists** (8,794,856 B) |

This closes the "dangling Vulkan declaration under LD_FAST" follow-up recorded in
`evidence/diagnosis-2026-12-08.md` (round-2 mpv `gpu-next` Vulkan failures).

## Changes

1. **`RiceShimGenerator.kt` — `ALW_APP_EXEC_SHIM` socket gate:** now
   `[ -S "$SOCK" ] && [ -z "$ALW_ISOLATED" ] && [ -z "$ALW_LD_FAST_ACTIVE" ]`.
   Under LD_FAST the gate stays closed → wrapped desktop apps (Firefox/Chromium/
   Electron wrappers delegate here) fall through to `exec alw-gui-run "$@"` and run
   in-session on the ld_fast router instead of a fresh slow PRoot domain.
2. **`ProotAppLauncher.kt` — host-side guard:** `spawnApp` refuses with
   `Result.failure` when `profile.executionBackend != PROOT`. Defense-in-depth for
   stale guest shims: the refusal makes the (old) shim's socket call return
   non-zero, which already falls through to the same `alw-gui-run` fallback.
   `RiceHostBridge.kt` needed **no change** — it is a thin protocol router; the
   enforcement point is `ProotAppLauncher`, which owns the profile state.
3. **`EnvironmentGenerator.kt` — backend-aware ICD selection:** new
   `PACKAGED_FREEDRENO_ICD` constant + `vulkanIcdPath(profile, storePath)` helper.
   LD_FAST profiles point `VK_ICD_FILENAMES`/`VK_DRIVER_FILES` at the packaged ICD
   for all three Turnip-exporting driver modes (TURNIP_KGSL/ZINK,
   ADRENO_PROPRIETARY_ZINK, FREEDRENO_KGSL); PROOT profiles keep the
   `/opt/drivers/turnip/active/...` store path unchanged (zero regression on the
   shipped default backend — `ProotRunnerTest` /opt assertions still green).
4. **`LdFastRunner.kt` — `sanitizeVulkanIcdEnv()`:** validates the exported ICD
   against the rootfs at launch: exists → keep; absent but packaged fallback
   exists → redirect; absent everywhere → drop the dangling declaration so the
   Vulkan loader falls back to default ICD discovery.

## Tests (5 new, all green)

| Test | Class | Assertion |
|---|---|---|
| `testAlwAppExecShimBypassesAppSpawnUnderLdFast` | `RiceShimGeneratorTest` (23 total, 0 fail) | gate combines SOCK + ALW_ISOLATED + ALW_LD_FAST_ACTIVE; alw-gui-run fallback intact |
| `testSpawnAppRefusedUnderLdFastBackend` | `ProotAppLauncherTest` (4 total, 0 fail) | LD_FAST profile → `Result.failure`, no PRoot process spawned |
| `vulkanIcdRedirectedToPackagedIcdAndValidatedAgainstRootfs` | `LdFastRunnerTest` (6 total, 0 fail) | packaged ICD present → kept; absent → declaration dropped |
| `testLdFastFreedrenoUsesPackagedIcdInsteadOfTurnipStore` | `EnvironmentGeneratorTest` (14 total, 0 fail) | LD_FAST + FREEDRENO_KGSL → packaged ICD |
| `testProotFreedrenoKeepsTurnipStoreIcd` | `EnvironmentGeneratorTest` | PROOT default → `/opt` store ICD unchanged |

## Deploy

- `app-debug.apk` (31,073,210 B, built 00:13) reinstalled on the Xiaomi Pad 8 over
  wireless adb (Tailscale): `adb install -r` → **Success** (session tree terminated
  by the reinstall as usual; device state persisted).
- New `alw-app-exec` gate + env changes ship in the APK; guest shims are
  re-materialized into the rootfs `/usr/local/bin` on the next session start
  (`RiceShimGenerator.installShims` runs inside `buildLaunchCommand`).

## Pending (out of scope this round)

- On-device behavioral check: launch a wrapped desktop app (e.g. Firefox) in a live
  LD_FAST session and confirm it runs in-session (no `lib_proot.so` PRoot domain,
  `ALW_LD_FAST_ACTIVE=1` in its environ) + `about:support` Hardware Decoding re-check
  (AC-04, user-performed GUI flow).
- Round-5 first-frame "tap-to-wake" follow-up (candidate separate task).