# TASK-055 — Feasibility Spike: `sylirre/fake-chroot-ng` as a PRoot/LD_FAST alternative backend

**Status:** Spike complete — verdict **NO-GO for adoption** (2026-12-08; see
[evidence/spike-log.md](evidence/spike-log.md))
**Owner:** OpenCode / local Linux environment; harness: `adb` + `run-as com.alw.workstation`
**Branch:** `main` (docs-only write scope; NO ALW source changes, NO APK reinstall)
**Device:** Xiaomi Pad 8 (`d370854b`, model `25097RP43G`), Android 16, kernel `6.6.118-android15-8`, `untrusted_app` target domain (spike runs via `run-as` → `u:r:runas_app` — see Caveats)
**Write scope:** `TASKS.md`, `docs/tasks/TASK-055/**` only. Host spike tree: `/tmp/chroot-ng-spike` (kept). Device temp: `/data/local/tmp/cng055-*` + guest `/root/cng*` (cleaned up after spike).

## Purpose

Evaluate [`sylirre/fake-chroot-ng`](https://github.com/sylirre/fake-chroot-ng) — a ptrace-free
chroot/bind-mount emulation for rootless SELinux Android (seccomp `RET_TRAP` → `SIGSYS` path
translation + userland ELF loader, freestanding static aarch64 binary, no libc) — as a
potential replacement/addition for the PRoot backend (TASK-040 era) and as a third comparison
point against `LD_FAST` (TASK-041).

Known baselines on this device (TASK-041 evidence): `10x bash -c true` PRoot ~421 ms,
`LD_FAST` ~93 ms; `gcc -O2 hello.c` PRoot ~455 ms, `LD_FAST` ~115 ms.

## Strict isolation rules (user-mandated)

1. Do NOT modify any ALW Kotlin/C source files; do NOT reinstall the APK (the working
   `LD_FAST` session and installed build stay untouched).
2. Clone and build `fake-chroot-ng` in `/tmp/chroot-ng-spike` (host) only; on-device staging
   is temp-only and cleaned up afterwards.
3. Stop after 2 failed attempts on any gate; report exact stdout/stderr + benchmark numbers.

## Go / No-Go gates

- **Gate 1 — Build & Android 16 seccomp coexistence:** build `chroot-ng` for aarch64
  (NDK / `aarch64-linux-gnu-gcc` / in-guest `gcc`); address `targetSdk=35` W^X (exec from
  `filesDir` vs `/data/local/tmp` vs `jniLibs`); boot the Arch `aarch64` glibc rootfs under
  `chroot-ng` and run `/usr/bin/bash -c "echo CHROOT_NG_OK && cat /etc/os-release"`.
- **Gate 2 — Static/Bun/CLI & benchmark (killer test):** `opencode --version` (static/Bun
  binary that forces PRoot fallback under `LD_FAST`); `getent ahostsv4 cloudflare.com`
  (DNS via `/etc/resolv.conf` bind); `10x bash -c true` and `gcc -O2 hello.c` benchmarks
  vs PRoot (~421/~455 ms) and `LD_FAST` (~93/~115 ms).
- **Gate 3 — GPU & VA-API quick check (only if Gates 1–2 pass):** with `/dev/kgsl-3d0` and
  `files/fakefs/tmp` bind-mounted: `GALLIUM_DRIVER=kgsl MESA_LOADER_DRIVER_OVERRIDE=kgsl
  eglinfo` and `vainfo --display drm --device /dev/kgsl-3d0`.

## Pre-spike findings (2026-12-08)

- Repo cloned to `/tmp/chroot-ng-spike/fake-chroot-ng` (depth 1). Freestanding: no libc,
  `-static -nostdlib`, own `_start`, linked at `0x1000000000` via `scripts/chroot-ng.ld`.
  Build: `make` with `aarch64-linux-gnu-*` cross toolchain (host test workflow) or native
  compiler on-device (Makefile auto-detects clang/gcc; `CC` overridable).
- Host cross-build (`clang --target=aarch64-linux-gnu`) FAILS by design: `src/rt/unistd_check.c`
  diffs the hermetic aarch64 syscall table against the build host's `<asm/unistd.h>` with
  `-Werror`; x86_64 host numbers mismatch. Decision: **build in-guest on the Pad 8** with the
  guest's native `gcc` (guest has `gcc`, `make`, `bash`, `tar`; `/usr/include/asm/unistd.h`
  present so the check unit passes natively).
- `docs/STATUS.md`: verified on-device Android 15 (kernel 5.15, rootless, SELinux, no userns):
  Alpine rootfs, interactive shell, `apk`, `git clone`, Go+cgo builds, `gcc` compile+link.
  Whole design depends on SELinux `execmem` → `chroot-ng --probe` is mandatory first.
- `run-as com.alw.workstation` runs in `u:r:runas_app:s0` with `Seccomp: 0` (adbd-forked,
  NOT zygote-forked) while the live app process (pid 27733) shows `Seccomp: 2,
  Seccomp_filters: 1` → **the Zygote seccomp filter is absent under run-as**; Gate 1's
  "coexists with Android 16 Zygote filter" cannot be directly exercised there. See Caveats.
- W^X probe: `run-as ... files/rootfs/archlinux-default/usr/bin/bash --version` →
  `run-as: exec failed ...: No such file or directory` (ENOENT, NOT EACCES) — consistent with
  exec permission being granted and the failure being the missing `PT_INTERP`
  (`/lib/ld-linux-aarch64.so.1` does not exist on Android). Definitive test pending: static
  `chroot-ng` binary exec from `filesDir`.
- DNS source for Gate 2: `files/fakefs/etc/resolv.conf` (fresh, synced 21:01:
  `192.168.51.1`, `1.1.1.1`, `8.8.8.8`). `/dev/kgsl-3d0` is `0666 u:object_r:gpu_device:s0`;
  `/dev/dri/renderD128` `0666 graphics_device`.

## Caveats to carry into the verdict

1. **Domain caveat:** spike runs under `run-as` (`runas_app`, no Zygote seccomp) per the
   harness rule; the production backend would run inside the app (`untrusted_app` + Zygote
   filter). Mitigating evidence: chroot-ng is verified on Android 15 devices in app-like
   contexts; ALW's `LD_FAST` already proves SIGSYS handling + seccomp coexistence inside the
   real app domain on this device.
2. **Packaging caveat:** if `filesDir` exec is blocked, `jniLibs` packaging would require an
   APK reinstall — excluded by isolation rule 1 — so a No-Go there must be reported, not
   worked around.
3. `chroot-ng` is "early development" per its README; the spike measures, it does not adopt.

## Execution log

- [x] 2026-12-08: repo cloned; README/Makefile/STATUS.md reviewed; host cross-build
      attempted (fails on unistd check, as designed); device facts gathered (kernel, seccomp
      domains, W^X probe, DNS source, device nodes).
- [x] Gate 1: **PASS (with caveat C1)** — in-guest build green (attempt 1); static binary
      execs from `filesDir` (W^X resolved, no packaging changes); `--probe` LIKELY VIABLE
      (execmem OK, seccomp OK); Arch rootfs boots (`CHROOT_NG_OK` + os-release, RC=0).
      Zygote-filter coexistence only indirectly supported (runas_app has `Seccomp: 0`).
- [x] Gate 2: **FAIL on killer test** — `opencode --version` fails on both tiers (seccomp
      and `-R`), 2 attempts, stop rule honored: in-image `$bunfs` chunk content corrupted
      mid-parse (`'\0'` at line 18); LD_FAST parses it (fails later on EEXIST mkdir — known
      fallback trigger); bare-PRoot harness starts Bun then aborts ~15 ms. DNS leg PASS
      (`getent ahostsv4 cloudflare.com` via fakefs resolv.conf bind). Benchmarks:
      `10x bash -c true` ~113 ms (LD_FAST ~80, PRoot 421); `gcc -O2 hello.c` 275 ms
      (LD_FAST 127, PRoot 455); compiled binary runs (`HELLO_CHROOT_NG`).
- [x] Gate 3: **SKIPPED** per instructions (condition: Gates 1–2 pass; Gate 2 failed its
      killer-test leg).
- [x] Cleanup verified (device temp artifacts removed, live LD_FAST session untouched,
      no stray processes); host spike tree kept.
- [x] **Verdict: NO-GO for adoption** (killer-test failure on the static/Bun class +
      slower than LD_FAST wherever it works). Full record:
      [evidence/spike-log.md](evidence/spike-log.md).

## Follow-up note (2026-12-08, post-spike — verdict unchanged, task stays closed)

User-directed read-only probes (no APK/source changes) deep-dived the spike's LD_FAST
`opencode` EEXIST observation: native loader-direct exec loads/parses/runs the 218 MB
ET_EXEC fine, but Bun's raw inline `svc #0` statx/openat existence checks bypass
`libvfs_preload` (Android host view → ENOENT) while PLT `mkdir` is translated (guest view →
EEXIST on every pre-existing state dir) — split-brain views; the proot fallback gives one
consistent view and works (RC=0). Env fixes exhausted (`$HOME`/`XDG_DATA_HOME`/`TMPDIR` all
ignored — data dir resolves via getpwuid). Full record:
[evidence/opencode-native-ldfast-probe-2026-12-08.md](evidence/opencode-native-ldfast-probe-2026-12-08.md).

**Hybrid idea recorded for later (user-mandated):** borrow chroot-ng's *selective*
`SECCOMP_RET_TRAP` → SIGSYS translation inside `libvfs_preload` (router-gated to the
`opencode`/`bun`/`bunx` class) as the candidate fix that would let these binaries run
natively under LD_FAST without the PRoot fallback. This is an LD_FAST-side technique borrow —
**not** a reversal of the chroot-ng NO-GO verdict.
