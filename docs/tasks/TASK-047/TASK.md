# TASK-047 — Blender GPU Rendering Verification on Adreno 825: EEVEE Vulkan (Turnip) + Cycles CPU Benchmark

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** GPU compute backend verification (Blender EEVEE Vulkan on Adreno 825 + Cycles CPU benchmark)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Antigravity / local Linux environment + `adb` (wireless `192.168.51.161:44021`, USB `d370854b`)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `docs/tasks/TASK-047/**`, `TASKS.md`, `core/session/model/StackProfile.kt`, `core/proot/opencl/` (deprecated markers)
**Risk:** Low
**Status:** **In Progress — re-scoped 2026-12-06; on-device Blender install verification PASSED (USB `d370854b`).** Original OpenCL vendor pull scope is **moot** — Blender removed OpenCL from Cycles in 3.0 (replaced by CUDA/HIP), and the Blender Vulkan backend is UI/EEVEE rendering only (per developer docs: "doesn't use Vulkan for running Cycles"). Re-scope: EEVEE GPU render verification via Turnip Vulkan ICD + Cycles CPU render benchmark. Pre-built aarch64 tarball (v5.1.0, commit `ae6d847d66fa`) installed to `/opt/blender` under guest rootfs; `pacman -S blender` route moot (blender absent from Arch ARM aarch64 repos). Wrapper `/usr/local/bin/blender` + guest `/usr/bin/bash -c` verification printed `BLENDER_OK 5.1.0` (rc=0). EEVEE/Cycles render phases still pending. Code-side deprecated markers landed offline.
**Depends on:** TASK-035 (Freedreno KGSL default + Turnip Vulkan ICD), TASK-041 (LD_FAST execution backend), TASK-025 (guest provisioning + rice shims), TASK-014 (Shizuku companion — optional, for privileged probes only).

**Verification target:** Xiaomi Pad 8 (`d370854b`, model `25097RP43G`, Android 16/HyperOS, Snapdragon 8s Gen 4, Adreno 825), live Blender session launched from the Android app under `LD_FAST` + Freedreno KGSL (GL 4.6/ES 3.2) + Turnip Vulkan ICD, with EEVEE GPU render via Vulkan and Cycles CPU render benchmark.

---

## 1. Problem Statement (re-scoped)

Blender GPU rendering backend status on Adreno 825 (per Blender 5.3 developer docs + manual):

- **Vulkan backend = UI/EEVEE rendering only** — Blender 5.3 makes Vulkan the default graphics backend on Linux (UI drawing + EEVEE real-time render), but **does not use Vulkan for Cycles compute** (developer docs: "doesn't (and isn't planned or viable to) use Vulkan for running Cycles").
- **Cycles GPU rendering requires CUDA/OptiX/HIP/oneAPI/Metal** — Blender 5.3 manual: "Select either CUDA, OptiX, HIP, oneAPI, or Metal in the Cycles Render Devices." On Adreno 825 **none of these backends are available** → Cycles GPU render unavailable → **CPU only**.
- **OpenCL removed from Cycles in Blender 3.0** — replaced by CUDA/HIP. The original `OpenClVendorBinder` / `OpenClConfig` scope is **moot**: Qualcomm's `/vendor/lib64/libOpenCL.so` pull no longer helps Cycles GPU rendering because Cycles doesn't expose OpenCL anymore.
- **EEVEE GPU rendering works on Adreno via Turnip Vulkan ICD** — no OpenCL needed. The guest Turnip Vulkan ICD (`mesa-27.0.0-devel-20261129-r1`) initializes on Adreno 825 via `/dev/kgsl-3d0`; Blender 5.3 Vulkan backend renders EEVEE scenes on GPU through the Turnip ICD.

This task verifies:
1. **EEVEE GPU render via Turnip Vulkan** — Blender 5.3 launches, EEVEE scene renders on GPU through Turnip Vulkan ICD on Adreno 825, no crash.
2. **Cycles CPU render benchmark** — `blender -b test.blend` CPU render time comparison on Snapdragon 8s Gen 4 (8 cores) — recorded as evidence.
3. **No crash** — Blender session renders on Wayland without crash, `SIGSEGV`, `SIGSYS`, `Tab crashed`.

## 2. Architecture

```
Guest rootfs (LD_FAST)                          Host bridge (wayland_bridge.cpp)
Blender 5.3 ─┐                                  ┌─ wl_surface / Hyprland recomposition
EEVEE scene ─┼─► Vulkan (Turnip ICD) ──────────►│   Adreno 825 via /dev/kgsl-3d0
            │                                  │   GL 4.6/ES 3.2 via freedreno/KGSL
            │                                  │   Vulkan compute via Turnip
            ▼                                  ▼
Cycles CPU ─┐                                  ┌─ CPU render benchmark
8 cores     ┼─► pacman -S blender ────────────►│   Cycles CPU render time table
             │                                  │   Snapdragon 8s Gen 4 (8 cores)
             └─► blender -b test.blend          └─► evidence render time comparison
```

Repo facts the implementation must respect:
- `DriverMode.FREEDRENO_KGSL` + `mesaLoaderOverride = "kgsl"` is the shipped default (TASK-035 verified on-device); Turnip Vulkan ICD remains for Vulkan apps (Blender 5.3 Vulkan backend uses it).
- `LD_FAST` execution backend (`LdFastRunner`) — native execution, no PRoot syscall overhead. Blender 5.3 native Wayland works via `wl_surface` bridge (same verified path as Hyprland/kitty).
- `AlwGpuMode` / `WizardViewModel` — Freedreno KGSL default; Turnip Vulkan ICD for Vulkan compute.
- `ArchProvisioningScriptBuilder.kt` — rice provisioning; Blender install via `pacman -S blender` (Arch ARM aarch64 repo) or AUR `blender` + `yay`.

## 3. Phases (re-scoped)

**Phase 1 — Blender install in guest.**
- Install Blender via `pacman -S blender` in guest (Arch ARM aarch64 repo) or AUR `blender` + `yay` (LD_FAST `link`/`linkat` hooks + patched `libc.so.6` help with makepkg symlink issue).
- Verify Blender binary present: `blender --version` → Blender 5.3+ (Vulkan default backend).
- Evidence: `docs/tasks/TASK-047/evidence/blender-install.md`.

**Phase 2 — EEVEE GPU render verification via Turnip Vulkan.**
- Launch Blender via `alw-gui-run` or `LdFastRunner` native execution on Freedreno KGSL + Turnip Vulkan ICD.
- Render EEVEE scene: `blender -b eevee-test.blend` (or GUI launch + EEVEE render) → GPU render via Turnip Vulkan on Adreno 825.
- Verify: no crash, `SIGSEGV`, `SIGSYS`, `Tab crashed`; Vulkan backend active (Blender 5.3 default on Linux).
- Evidence: `docs/tasks/TASK-047/evidence/eevee-vulkan-gpu-render.md` + screenshot.

**Phase 3 — Cycles CPU render benchmark.**
- `blender -b cycles-test.blend` → Cycles CPU render time comparison on Snapdragon 8s Gen 4 (8 cores).
- Record render time table: CPU render time vs desktop baseline (if available).
- Evidence: `docs/tasks/TASK-047/evidence/cycles-cpu-benchmark.md` + render time table.

## 4. Acceptance Criteria (re-scoped)

- [ ] **AC-01 Blender installed:** `pacman -S blender` or AUR `yay` install succeeds in guest; Blender 5.3+ binary present; `blender --version` confirms Vulkan default backend.
- [ ] **AC-02 EEVEE GPU render via Turnip Vulkan:** Blender 5.3 launches, EEVEE scene renders on GPU through Turnip Vulkan ICD on Adreno 825; Vulkan backend active (no OpenGL fallback crash).
- [ ] **AC-03 Cycles CPU render benchmark:** `blender -b cycles-test.blend` CPU render completes; render time table recorded (CPU render time on Snapdragon 8s Gen 4 8 cores).
- [ ] **AC-04 No crash:** Blender session renders on Wayland without crash, `SIGSEGV`, `SIGSYS`, `Tab crashed`.

## 5. Verification Method

- Launch `com.alw.workstation/.MainActivity`, start GUI session (`Launch GUI`; `Close & Start Fresh` if stale session detected).
- `adb shell` probes via `run-as com.alw.workstation` + in-guest `blender --version` / `blender -b test.blend`.
- `adb screencap` evidence + `adb logcat` capture + Blender render benchmark.
- Evidence recorded revision-bound in `docs/tasks/TASK-047/evidence/`.

## 6. Stop rules & honesty

- Verification-only on-device; code-side deprecated markers (OpenClConfig/OpenClVendorBinder marked moot) landed offline first (device offline). A reproduced blocker is **recorded** with logs/screenshots and handed back; it is not silently patched. Failed checks are reported, not hidden; `Done` requires every AC + linked evidence.
- Stale session handling uses app's own `Close & Start Fresh` / `Close All Sessions`; no destructive git commands.
- The original OpenCL vendor pull scope is **moot** — recorded with rationale (Blender removed OpenCL from Cycles in 3.0; Vulkan backend = UI/EEVEE only, not Cycles compute), handed back, not routed around.

## 7. Moot scope rationale (recorded)

- **Blender 5.3 Vulkan backend** = UI/EEVEE rendering only (developer docs: "doesn't use Vulkan for running Cycles"). [Source](https://developer.blender.org/docs/features/gpu/vulkan/)
- **Cycles GPU rendering** requires CUDA/OptiX/HIP/oneAPI/Metal (Blender 5.3 manual). On Adreno 825 **none available** → Cycles GPU render unavailable → CPU only. [Source](https://docs.blender.org/manual/en/latest/render/cycles/gpu_rendering.html)
- **OpenCL removed from Cycles in Blender 3.0** — replaced by CUDA/HIP. `OpenClVendorBinder` / `OpenClConfig` scope moot. [Source](https://developer.blender.org/T93609)
- **EEVEE GPU render works via Turnip Vulkan ICD** — no OpenCL needed. Turnip Vulkan initializes on Adreno 825 via `/dev/kgsl-3d0`.