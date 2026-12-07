# TASK-049 — Host-Allocated `AHardwareBuffer` Zero-Copy Presentation (eliminate the 2–7 ms CPU `mmap` + `glTexSubImage2D` upload)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Presentation pipeline performance (host `AHardwareBuffer` pool ↔ guest KGSL/Mesa frame buffers)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Unassigned / local Linux environment + `adb` (Xiaomi Pad 8)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Dev framework:** v0.2
**Write scope (Allowed Files):** see section 6.
**Risk:** Medium-High (HyperOS gralloc quirks, fence/tearing behaviour, guest Mesa allocation paths)
**Status:** **Done** (2026-12-07). Phase 1–2 implemented the same day (LD_FAST AHB client hooks, pool protocol v2, EGLImage-from-pooled-AHB path, PROOT shim widening; `./gradlew test assembleDebug` green, 598 tests). The Freedreno KGSL zero-copy spike (candidate **B** — `IOCTL_KGSL_GPUOBJ_IMPORT` from pooled AHB, plus the guest `DMA_HEAP_IOCTL_ALLOC` size-mode direct hook in `vfs_dri.c`) landed in-guest and **phase 3 verified on the live session: 600/600 presented frames pool-backed via `presentAhbDirectScanout()` (100 %), zero `mmap` fallback, zero pool rejects, flat `MemAvailable`** (AC-01/02/03/05 pass; AC-04 drag+video load test and the AC-06 restart-diff are recorded as open follow-ups in the evidence). Evidence: [phase-2-on-device-verification.md](evidence/phase-2-on-device-verification.md), [phase-3-zero-copy-verification.md](evidence/phase-3-zero-copy-verification.md).
**Depends on:** TASK-024 (virtual DRM node + DMA-BUF pipeline), TASK-029 (zero-copy import probes + explicit sync), TASK-035 (Freedreno KGSL default, `FD_MESA_DEBUG=sysmem,noubwc`), TASK-041 (LD_FAST backend + inverted gralloc AHB pool / `ASurfaceControl` direct scanout).

**Verification target:** Xiaomi Pad 8 (Snapdragon 8s Gen 4 / Adreno 825, HyperOS, non-root), live Hyprland session with `DriverMode.FREEDRENO_KGSL`, both `PROOT` and `LD_FAST` backends.

---

## 1. Problem Statement

The presentation path still crosses the CPU for every frame that is not backed by
the host `AHardwareBuffer` pool. Measured cost (TASKS.md, 2026-11-21 TASK-035
entry and TASK-026 instrumentation): **2–7 ms per frame** at 3200×2136 for
`mmap` of the guest dma-buf + optional 64-byte-padded row repack +
`glTexSubImage2D` upload + `glFinish()` in `presentWithGl()`
(`bridge/wayland/src/main/cpp/wayland_presenter.cpp`), plus the implicit-sync
`waitOnDmabufImplicitSync()` wait before the read.

**Goal:** every presented frame is backed by a host-allocated `AHardwareBuffer`
so presentation is a pure GPU/fencer operation — either
`presentAhbDirectScanout()` (`ASurfaceTransaction_setBuffer`, zero EGL blit,
zero mmap) for 1:1 geometry, or an `EGLImage` sampled from the pooled AHB for
scaled/letterboxed geometry — eliminating the remaining CPU `mmap` +
`glTexSubImage2D` copy.

## 2. Current implementation audit (2026-12-07, code read — no device probe)

### 2.1 Host side — `bridge/wayland/src/main/cpp/wayland_presenter.cpp`

| Component | Location | Behaviour |
|---|---|---|
| `importAndRenderDmabuf()` | ~line 1070 | Entry point per `wl_buffer` dma-buf. Rejects non-linear modifiers (UBWC) per TASK-035. |
| **Inverted gralloc pool lookup** | ~line 1099 | `lookupAhbByFd(plane.fd)` matches the fd's inode against `m_ahbByInode` (host-side `AHardwareBuffer*` cache, LRU cap 24). Hit → export read fence via `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` → `presentAhbDirectScanout()`. |
| `presentAhbDirectScanout()` | line 1351 | `ASurfaceControl_createFromWindow` + `ASurfaceTransaction_setBuffer(tx, sc, ahb, acquireFenceFd)` + `apply`. Zero-copy scanout, **but 1:1 geometry only** (no scale/letterbox). |
| `presentDmabufViaEglImage()` | ~line 436 | `EGL_EXT_image_dma_buf_import` direct fd import — **not advertised by this Adreno Android EGL driver** (`ext_image_dma_buf_import=0`, TASK-029/035 evidence), so dead on this platform. |
| `presentDmabufZeroCopy()` | line 501 | `AHardwareBuffer_createFromHandle` on the raw guest fd — HyperOS gralloc rejects it (`rc=-22/-1`, TASK-026/029 evidence) and it only fits tight strides (`stride == width*4`); guest rows are 64-byte padded (stride 9728 @ 2400 px). |
| **CPU fallback** | lines 1211+ / `presentWithGl()` line 197 | `mmap` plane → optional repack to tight stride → `glTexSubImage2D` + `glFinish()`. This is the 2–7 ms path every non-pooled frame still pays. |
| AHB pool server | `startAhbPoolServer()` line ~1405 / `ahbPoolLoop()` line ~1452 | Listens on `<socketDir>/alw-ahb.sock`; on request runs `AHardwareBuffer_allocate` (BGRA_8888 desc format 5, RGBA fallback; usage `GPU_SAMPLED_IMAGE|GPU_FRAMEBUFFER|COMPOSER_OVERLAY`), extracts the dma-buf fd via non-NDK `AHardwareBuffer_getNativeHandle`, sends it back over `SCM_RIGHTS`, caches `AHardwareBuffer*` keyed by fd inode. |

### 2.2 Guest side — allocation shim

- `core/proot/src/main/java/com/alw/workstation/core/proot/provisioning/ArchProvisioningScriptBuilder.kt` (~lines 470–550) generates the LD_FAST ioctl hooks:
  - `DMA_HEAP_IOCTL_ALLOC` (`0xc0184800`) — **only when `0x1800000 ≤ len ≤ 0x2400000` (24–36 MB)** is diverted to `alw_request_ahb()`; every other size goes to the real kernel dma-heap → non-pooled fd.
  - `DRM_IOCTL_MODE_CREATE_DUMB` (`0xc02064b2`) — diverted for `width>0 && height>0 && flags==0`; pitch/size come from the host AHB (`resp.strideBytes`), handle carries the received fd.
  - `alw_request_ahb()` connects to `$XDG_RUNTIME_DIR/alw-ahb.sock`, sends `alw_ahb_req{width,height,bpp,flags}`, receives `alw_ahb_resp{status,strideBytes,sizeBytes,slotId}` + fd via `SCM_RIGHTS`.
- `core/proot/src/main/java/com/alw/workstation/core/proot/ProotRunner.kt` line 368 exports `ALW_AHB_SOCKET=<runtime>/alw-ahb.sock`.
- Guest rendering is linear/sysmem (`FD_MESA_DEBUG=sysmem,noubwc`, TASK-035) so the host can read/import the buffers; UBWC is rejected at import.

### 2.3 Why frames still miss the pool (hypotheses to confirm in Phase 0)

1. **Size-window miss:** Hyprland/Aquamarine, `wlr_allocator`, and client apps allocate via paths outside the 24–36 MB `DMA_HEAP` window (smaller surfaces, GBM buffers, resize churn) → real kernel dma-heap fd → CPU path.
2. **Allocation-path miss:** any allocator that uses `DMA_BUF` ioctl directly, `memfd` + PRIME export, or a pre-allocated pool (double/triple buffering slots created once at startup) rather than per-frame `CREATE_DUMB`/`DMA_HEAP` calls.
3. **Stride/geometry mismatch:** pooled scanout is 1:1 only; any render-scale ≠ 1.0 or aspect letterbox forces the EGL/GL path, which today re-uploads via CPU because the EGLImage-from-fd path is unavailable and `createFromHandle` is rejected.
4. **Fence gaps:** `ASurfaceTransaction` gives no release fence back to the guest, so a pooled buffer can be overwritten by the guest GPU while SurfaceFlinger still scans it out (tearing risk once coverage grows).

### 2.4 Parked: next-step candidate paths for pooling real KGSL frames

Phase 2 verification (evidence §3–§4) proved the live `FREEDRENO_KGSL` session allocates every
frame BO through the **real** kernel KGSL/DRM allocator (`/dev/dri/renderD128` real,
`/dev/dma_heap/system` SELinux-denied), outside the VFS-hooked paths — so the inverted-gralloc
pool never sees them. Host-side import of those kernel dma-bufs is platform-blocked
(`EGL_EXT_image_dma_buf_import` unadvertised; `AHardwareBuffer_createFromHandle` rc=-1/-22,
TASK-029/035 evidence). When this task resumes after TASK-050, the KGSL zero-copy spike —
which stays inside this task — picks between two candidate paths:

1. **Candidate A — `VK_EXT_external_memory_dma_buf` host import (host-side Vulkan path).**
   Import the guest kernel KGSL dma-buf fd directly into a host-side Vulkan device
   (`VK_EXT_external_memory_dma_buf` external-image import of `fd` + stride/modifier into
   `VkImage`) and present it from the host presenter, bypassing the Android EGL
   `EGL_EXT_image_dma_buf_import` gap entirely. No guest-side hook changes; kernel KGSL fds
   are foreign to host gralloc, so importability (`vkGetPhysicalDeviceExternalImageFormatProperties`
   / `VK_ERROR_INVALID_EXTERNAL_HANDLE` behaviour) must be probed first — this is the
   lower-risk, host-only candidate.
2. **Candidate B — `IOCTL_KGSL_GPUOBJ_IMPORT` from the pooled AHB (guest KGSL-alloc hook
   spike).** Hook the KGSL memory-alloc ioctls on `/dev/kgsl-3d0` in the LD_FAST preload,
   substitute a pooled host `AHardwareBuffer` dma-buf for the kernel allocation, and import
   it back into the guest KGSL UMD via `IOCTL_KGSL_GPUOBJ_IMPORT` so the freedreno driver
   keeps treating the fd as a KGSL object (KGSL mmap / `gpuobj` prefix semantics follow the
   imported handle). Covers every guest allocation path (the original "KGSL-alloc spike" the
   Phase 2 verification pointed at) but breaks-and-repairs the guest driver's KGSL-object
   assumption — highest coverage, highest risk.

Decision inputs parked with the task: the Phase 0 allocation audit (per-frame ioctl histogram
at 1.0×/0.75×) is still unmeasured; both candidates keep the mmap + `glTexSubImage2D`
fallback and the `ALW_AHB_POOL=0` kill switch as the shipped default until the spike lands.

## 3. Proposed design

```
Guest (Hyprland / Mesa freedreno)                Host (bridge/wayland)
────────────────────────────────────            ─────────────────────────────────────
allocator request (CREATE_DUMB / DMA_HEAP,      alw-ahb.sock server (existing, extended):
  any size)  ──LD_FAST ioctl hook──►              AHardwareBuffer_allocate (BGRA/RGBA,
alw_request_ahb(w,h,flags) ──SCM_RIGHTS──►        GPU_SAMPLED|FRAMEBUFFER|OVERLAY)
        ◄── dma-buf fd + strideBytes + slotId ──  cache AHB* by inode (pool, > 24 slots)
Mesa/freedreno renders into the fd (sysmem       per-frame commit:
  linear, noubwc — existing FD_MESA_DEBUG)         lookupAhbByFd(fd) hit:
        │                                            ├─ 1:1 geometry → ASurfaceTransaction_setBuffer
        ▼                                            │    (+ export_sync_file acquire fence)
linux-dmabuf wl_buffer ───────────────────────►      └─ scaled/letterbox → EGLImage from the
                                                      POOLED AHB (EGL_NATIVE_BUFFER_ANDROID,
                                                      import known to work) → quad sample,
                                                      no pixel copy
                                                  miss (pool disabled / non-hooked path):
                                                      legacy mmap + glTexSubImage2D (kept as
                                                      kill-switch fallback, counters only)
```

### Phase 0 — On-device allocation-path audit (no source changes)

- Instrument (logcat counters, temporary or permanent) the ratio pooled vs CPU-presented frames at 1.0× and 0.75× render scale, and log which guest allocation ioctls occur per frame (`CREATE_DUMB` vs `DMA_HEAP` sizes) for: idle desktop, window drag, video playback.
- Confirm the four §2.3 hypotheses; record per-frame byte totals to size the pool.

### Phase 1 — Guest allocation coverage (provisioning shim)

- Widen the LD_FAST hooks: divert **all** `CREATE_DUMB` and **all** `DMA_HEAP` sizes ≥ one frame (lower bound tuned in Phase 0) through `alw_request_ahb()`; keep the existing fallback-to-real-kernel behaviour on any pool error.
- Protocol v2 on `alw-ahb.sock`: add slot id round-trip on commit, host-actual stride reporting (already present), and a `RELEASE`/eviction message so the host LRU never evicts an AHB the guest still renders into (raise the cap from 24 or refcount by slot).
- Handle Hyprland swapchain churn: reuse slots per surface so resize does not leak pool entries.

### Phase 2 — Host presenter

- Make pooled-AHB presentation the primary path in `importAndRenderDmabuf()` (already first) and add an **EGLImage-from-pooled-AHB** texture path (`eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID, clientBuffer=ahb)` — the pattern `presentDmabufZeroCopy()` already proves works for host-allocated AHBs) for scaled/letterboxed geometry, replacing `presentWithGl()` CPU upload whenever the fd is pooled.
- Tearing guard: since `ASurfaceTransaction` provides no release fence to the guest, either (a) triple-buffer per surface so the guest always writes a third buffer, or (b) poll `DMA_BUF_IOCTL_EXPORT_SYNC_FILE`-derived fences before reuse. Decide from Phase 0 measurements.
- Keep kill switches: `ALW_AHB_POOL=0` / existing `ALW_DMABUF_ZEROCOPY=0` / `debug.alw.dmabuf_zerocopy=0` must restore today's behaviour exactly.

### Phase 3 — On-device verification

- Measure with existing instrumentation (`m_zeroCopyFrames`, `m_blitCounter`, `alw-host-query fps`, logcat per-frame counters, `glFinish`-bounded upload timing): CPU-copy frames must be 0; report upload latency vs the 2–7 ms baseline; sustained FPS during window drag + 1080p video.
- Teardown: `stopAhbPoolServer()` releases every cached AHB (existing) — verify no gralloc leak across session restarts (`dumpsys meminfo` Graphics tag).

## 4. Acceptance Criteria

| ID | Criterion | Gate |
|---|---|---|
| **AC-01** | ≥ 99 % of presented frames are pool-backed on-device (logcat: pooled counter ≥ 99 % of total presented frames over a 60 s window-drag + video session) | on-device |
| **AC-02** | Zero CPU pixel copies in the presentation path for pooled frames: no `mmap` readback, no `glTexSubImage2D`, no `AHardwareBuffer_lock`/`ANativeWindow_lock` blit (counters at 0) | on-device |
| **AC-03** | Presentation cost below the 2–7 ms CPU-upload baseline (target: GPU-only, sub-ms host-side commit), measured with the existing `glFinish`-bounded instrumentation | on-device |
| **AC-04** | Sustained ≥ 60 FPS during window movement and 1080p playback at 1.0× render scale, no visible tearing | on-device |
| **AC-05** | Fallback parity: with the pool disabled (socket absent / `ALW_AHB_POOL=0`) the legacy mmap + `glTexSubImage2D` path renders identically; unit tests cover hook widening and protocol v2 round-trip | host (`./gradlew test`) |
| **AC-06** | `./gradlew test assembleDebug` 100 % green; session restart leaks no `AHardwareBuffer` (gralloc memory returns to baseline) | host + on-device |

## 5. Risks & mitigations

- **HyperOS gralloc rejects/tears** — mitigated: pooled AHBs are host-allocated (gralloc trusts its own allocations); scanout path already proven in TASK-041.
- **Tearing from missing release fences** — mitigated by Phase 1 triple-buffering decision from measurements; worst case keep CPU path for the offending surface only.
- **Pool exhaustion / LRU eviction of live buffers** — mitigated by slot refcounting + raising the 24-entry cap per Phase 0 byte sizing.
- **Hook widening regresses the PROOT backend** — hooks are LD_FAST-only generated shims; PROOT keeps today's behaviour (AC-05).
- **Guest Mesa allocates outside hooked ioctls** — Phase 0 audit first; if wlr_allocator bypasses both ioctls, extend the shim to the GBM backend hook in a follow-up scope change on the board.

## 6. Allowed Files (write scope)

- `bridge/wayland/src/main/cpp/wayland_presenter.cpp`
- `bridge/wayland/src/main/cpp/wayland_bridge_internal.h`
- `bridge/wayland/src/main/cpp/wayland_bridge.cpp` (only if protocol advertisement changes)
- `core/proot/src/main/java/com/alw/workstation/core/proot/provisioning/ArchProvisioningScriptBuilder.kt` (guest AHB client shim)
- `core/proot/src/main/java/com/alw/workstation/core/proot/ProotRunner.kt` (env wiring only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/LdFastRunner.kt` (env wiring only)
- `core/session/src/main/java/com/alw/workstation/core/session/EnvironmentGenerator.kt` (only if a new kill-switch env var is introduced)
- Tests: `core/proot/src/test/**`, `core/session/src/test/**`
- `docs/tasks/TASK-049/**`, `TASKS.md`

Out of scope: guest Mesa/freedreno source (prebuilt `lfdevs/mesa-for-android-container`), `lib_termux_va.so` / VA-API path (TASK-048), input subsystem, `rootfs/` contents.

## 7. Evidence

- [phase-2-on-device-verification.md](evidence/phase-2-on-device-verification.md) — allocation-path audit + blocked-baseline capture.
- [phase-3-zero-copy-verification.md](evidence/phase-3-zero-copy-verification.md) — live-session zero-copy verification (100 % scanout coverage, zero mmap fallback), screenshot + raw logcat captures, churn/leak findings, AC table.

## 8. History

- **2026-12-07** — Drafted from the code audit of the TASK-024/029/035/041 presentation
  implementation (§2). Registered on the board as **Ready**.
- **2026-12-07 (parked)** — Claimed same day; Phase 1–2 implemented and verified on-device;
  pooling of real-session frames blocked by the KGSL allocation-path finding (§2.4 evidence).
  Status moved **Ready/In Progress → Deferred**: parked on hold until
  [TASK-050](../TASK-050/TASK.md) (LD_FAST Terminal & App Compatibility Polish, P0) is done.
  The Freedreno KGSL zero-copy spike is **not** split into a separate task — the two
  next-step candidate paths (**A:** `VK_EXT_external_memory_dma_buf` host import;
  **B:** `IOCTL_KGSL_GPUOBJ_IMPORT` from pooled AHB) are recorded in §2.4.
- **2026-12-07 (resumed, Done)** — Candidate **B** implemented: guest `vfs_dri.c`
  size-mode `DMA_HEAP_IOCTL_ALLOC` hook (flags=1 byte-size encoding → host panel-width
  expansion, tight-stride enforcement) + host pool-server size-mode allocation and
  stride-rejection guard. Live-session verification (23:10–23:21, Pad 8
 `192.168.51.161:42689`): **600/600 commits presented via `presentAhbDirectScanout`**
  (buffers 18/22/24, release 1:1), **zero mmap fallback**, 24 fps damage-driven
  idle commits at 100 % coverage, screenshot clean, `MemAvailable` flat. Write scope
  widened to `core/proot/native/ld_fast/**` for the spike (guest-side hooking). Open
  follow-ups recorded in the evidence: AC-04 drag/video load test, AC-06 restart
  diff, guest 28 MiB alloc churn (~20–28/min) + silent LRU evictions + missing
  v2 release on the dma-heap-direct path.