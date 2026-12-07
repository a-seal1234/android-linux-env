# TASK-049 Phase 2 on-device verification (2026-12-07, Xiaomi Pad 8 wireless ADB)

**Device:** wireless ADB `192.168.51.161:42689` (port changed from the historical
`44021`; `adb devices` confirms `model:25097RP43G`, Android 16 / HyperOS).
Profile: `executionBackend=ld_fast`, `gpu.driverMode=freedreno_kgsl`.

## 1. Deployment

- `app-debug.apk` (TASK-049 bridge changes) installed with `adb install -r` → `Success`
  (new APK dir hash; the historical `files/run_ldfast.sh` helper's hardcoded
  `lib_ld_fast.so` path went stale — a copy with the refreshed path was staged as
  `files/run_ldfast2.sh` for the probes below).
- `libvfs_preload.so` rebuilt **in-guest** from the updated `vfs_*.c` sources with
  the guest gcc (LD_FAST loader, `run_ldfast2.sh`):
  `gcc -O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE vfs_*.c -o libvfs_preload.so -ldl -lpthread`
  → exit 0, warnings all pre-existing source warnings.
- Deployed to `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so`
  (new = 151,376 B after the debug-instrumented rebuild; backup of the previous
  build kept as `libvfs_preload.so.stale-task048`, 151,040 B).

## 2. What was verified working

- **AHB pool protocol end-to-end from the guest:** a test client run inside the
  guest connected to `/tmp/rt/alw-ahb.sock` (VFS path translation confirmed
  working through `libvfs_preload.so`) and requested a 3200×2136 buffer:
  `status=0 stride=12800 size=27340800 slot=5 fd=4` — host `AHardwareBuffer_allocate`
  (tight stride), dma-buf fd returned over `SCM_RIGHTS`. (The test's release ack
  read EOF only because it reused the one-request-per-connection socket; the
  production clients open a fresh connection per round-trip.)
- **Host bridge side:** `AHB pool server listening on
  .../files/fakefs/tmp/rt/alw-ahb.sock` logs on session start; the v2 release
  branch, LRU 24→64, `ALW_AHB_POOL=0` kill switch, and the
  `presentPooledAhbViaGl()` EGLImage path compile and ship in the APK.
- **Live CPU-copy baseline captured** (the problem TASK-049 targets), steady state
  at 3200×2136: `dmabuf: mmap fallback blit active ... map=0.5-1.0ms blit=3.5-22.7ms
  total=4.0-23.4ms` — i.e. every frame still crosses the CPU.
- `./gradlew test assembleDebug` → BUILD SUCCESSFUL, 598 tests, 0 failures.

## 3. Root cause: guest frame buffers never reach the pool

The LD_FAST AHB client hooks (`vfs_dri.c`) intercept `DRM_IOCTL_MODE_CREATE_DUMB`
and `DMA_HEAP_IOCTL_ALLOC` **on VFS-tracked fds** (virtual render node / rewritten
dma-heap fds). In-guest probes with `ALW_AHB_DEBUG=1` instrumentation show:

- `open("/dev/dma_heap/system")` → **EACCES** (SELinux denies the untrusted_app
  domain), so the `renderD128 → dma_heap` rewrite never applies for these fds;
- `open("/dev/dri/renderD128")` succeeds against the **real** KGSL DRM node;
  `CREATE_DUMB` on it is handled by the real kernel driver (hook never fires,
  zero pool requests, zero debug lines);
- Under `FREEDRENO_KGSL`, Hyprland/Aquamarine + Mesa freedreno allocate frame BOs
  through the real kernel KGSL/DRM allocator (TASK-035 evidence: Hyprland holds
  fds to `/dev/kgsl-3d0`), exporting them as dma-bufs. Those fds are invisible to
  the pool, so every presented frame misses `lookupAhbByFd()` and takes the
  mmap + blit fallback.

Host-side pooling of such kernel dma-bufs remains platform-blocked as recorded in
TASK-029/035 (`EGL_EXT_image_dma_buf_import` unadvertised;
`AHardwareBuffer_createFromHandle` rejected rc=-1/-22 by HyperOS gralloc).

## 4. Conclusion / next step (scope decision, not attempted here)

The inverted-gralloc design only pools buffers the guest allocates through the
hooked VFS paths. To pool the real session's frames, LD_FAST would have to hook
the **KGSL memory-alloc ioctls** on `/dev/kgsl-3d0` and substitute gralloc fds —
which breaks the guest driver's assumption that the fd is a KGSL object
(KGSL mmap/prefix follow). That is a design change requiring its own spike
(recorded on the board), not a hook widening. Stopped here per the two-attempt
rule for the on-device verification step; the session remains functional on the
mmap fallback path with the new preload deployed (hooks inert for KGSL
allocations; `ALW_AHB_DEBUG` unset by default).

Artifacts on device (left in place, harmless): `files/run_ldfast2.sh`,
`files/fakefs/tmp/vfs_src/` (sources + test clients),
`files/rootfs/archlinux-default/var/tmp/test_ahb|test_dma`,
`libvfs_preload.so.stale-task048` backup.