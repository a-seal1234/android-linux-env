# TASK-055 evidence — `fake-chroot-ng` feasibility spike log

**Date:** 2026-12-08 · **Device:** Xiaomi Pad 8 `d370854b` (USB), model `25097RP43G`, Android 16,
kernel `6.6.118-android15-8-ge56cf6b09cca-ab15511674-4k` · **App:** `com.alw.workstation`
(targetSdk 35, pid 27733 during spike) · **Harness:** `adb` + `run-as com.alw.workstation`
(domain `u:r:runas_app:s0`, uid `u0_a446`) · **Rootfs:** `files/rootfs/archlinux-default`
(Arch Linux ARM, aarch64, glibc 2.43, gcc 16.1.1, bash 5.3.20).

**Isolation compliance:** no ALW Kotlin/C source modified, no APK reinstall, live `LD_FAST`
session untouched (verified post-spike: session `lib_ld_fast.so` tree alive). All device
artifacts temp-scoped and cleaned; host spike tree kept at `/tmp/chroot-ng-spike`.

**Upstream:** [`sylirre/fake-chroot-ng`](https://github.com/sylirre/fake-chroot-ng) @ main,
depth-1 clone 2026-12-08; binary reports `chroot-ng 1.6.0`.

---

## 0. Environment facts

| Fact | Value | Source |
|---|---|---|
| run-as SELinux domain | `u:r:runas_app:s0:c190,c257,c512,c768` | `id -Z` |
| run-as seccomp state | `Seccomp: 0`, `Seccomp_filters: 0` | `/proc/self/status` |
| live app process seccomp | `Seccomp: 2`, `Seccomp_filters: 1` (Zygote filter present) | `/proc/27733/status` |
| `/data/local/tmp` from run-as | list `Permission denied` (not used in the end) | `ls` |
| DNS source | `files/fakefs/etc/resolv.conf` (synced 21:01: `192.168.51.1`, `1.1.1.1`, `8.8.8.8`); rootfs `/etc/resolv.conf` also populated | `cat` |
| `/dev/kgsl-3d0` | `0666 u:object_r:gpu_device:s0` | `ls -lZ` |
| harness staleness | `files/run_ldfast.sh` hardcodes an old APK path; spike used a sed-derived `files/run_ldfast055.sh` (deleted in cleanup) pointing at `/data/app/~~3jddynxXdSgMR0u42LxvfA==/com.alw.workstation-f1USuntSS7WEfixj-jaAMw==/lib/arm64/` | `pm path` |

**Caveat C1 (domain):** `runas_app` is adbd-forked, NOT zygote-forked → no Zygote seccomp
filter under run-as. Gate 1's "coexists with Android 16 Zygote filter" is therefore
*indirectly* supported only: (a) chroot-ng `docs/STATUS.md` verifies the seccomp
`RET_TRAP`→SIGSYS tier on real Android 15 devices in app-like (zygote-forked) contexts;
(b) ALW `LD_FAST` already proves SIGSYS handling + seccomp coexistence inside the real
`untrusted_app` domain on this device (TASK-041 `install_sigsys_handler` work). A direct
test would require app-side integration — excluded by the isolation rules.

## 1. Build (Gate 1, leg 1)

- **Host cross-build attempted, failed by design** (not a spike defect):
  `make CC="clang --target=aarch64-linux-gnu"` → `src/rt/unistd_check.c` (-Werror) diffs the
  hermetic aarch64 syscall table against the host x86_64 `<asm/unistd.h>`:
  `error: '__NR_fremovexattr' macro redefined` (16 vs 199), `__NR_getcwd` (17 vs 79), …
  The check unit "compiles to nothing"; it only guards number agreement.
- **In-guest native build — PASS (attempt 1):**
  - Source transfer: adb-stdin pipe hung (killed); used in-guest
    `git clone --depth 1 https://github.com/sylirre/fake-chroot-ng /root/cng` via the
    LD_FAST harness — RC=0 (guest network + DNS fine under LD_FAST).
  - `make -C /root/cng` via harness — RC=0, `built build/chroot-ng`. Makefile auto-detected
    the guest's `aarch64-linux-gnu-gcc`; `unistd_check.c` passed natively (Arch headers
    complete); `scripts/chroot-ng.ld` worked with the guest linker.
  - Binary: 2,489,392 B, `ET_EXEC`, `Machine: AArch64`, entry `0x101e280`, linked at
    `0x1000000000` image per design. Pulled to host: `/tmp/chroot-ng-spike/chroot-ng-device`.

## 2. W^X / exec location (Gate 1, leg 2)

| Probe | Result | Interpretation |
|---|---|---|
| `run-as … files/rootfs/archlinux-default/usr/bin/bash --version` | `run-as: exec failed …: No such file or directory` (ENOENT, **not** EACCES) | exec permission granted; failure = missing `PT_INTERP` (`/lib/ld-linux-aarch64.so.1` absent on Android) |
| shebang script in `filesDir` (`#!/system/bin/sh`) | `FILES_DIR_SCRIPT_EXEC_OK` | exec path works |
| **static `chroot-ng` exec from `filesDir`** | `chroot-ng 1.6.0 (built Dec  8 2026 14:10:52)`, RC=0 | **`targetSdk=35` W^X concern does NOT block static binaries from `filesDir` under this domain. No `/data/local/tmp`, no `jniLibs` packaging, no APK reinstall needed.** |

## 3. Capability probe (`chroot-ng --probe`, Gate 1, leg 3)

```
kernel:
  release   6.6.118-android15-8-… (parsed 6.6)   machine aarch64
  seccomp-BPF floor (>=3.5): yes
process:  pagesize 4096   hwcap 0xefbfffff   at_secure 0   uid=10446 …
seccomp:  prctl(GET_SECCOMP) present (current mode 0)
          filter RET_ERRNO    WORKS
execmem (anon mmap RW -> mprotect RX -> execute):
          RESULT    OK (executed thunk)
noexec mounts:  / noexec=no   . noexec=no
verdict:  primary in-process tier: LIKELY VIABLE
```

## 4. Rootfs boot (Gate 1, leg 4) — **PASS**

```
$ chroot-ng -u -E HOME=/root -E PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
      <rootfs> /usr/bin/bash -c "echo CHROOT_NG_OK && cat /etc/os-release"
chroot-ng: warning: no temp directory can stand in for the /dev/shm this host lacks, …
           (point $TMPDIR at a directory nobody else can write: mode 0700, or sticky like 1777)
CHROOT_NG_OK
NAME="Arch Linux ARM"
PRETTY_NAME="Arch Linux ARM"
ID=archarm
ID_LIKE=arch
BUILD_ID=rolling
…
BOOT_RC=0
```

Warning resolved with host-side `TMPDIR=/data/data/com.alw.workstation/files/cng055-tmp`
(0700, app-owned; spike-scoped, deleted in cleanup) — recheck printed `GATE1_RECHECK_OK`
with zero warnings. glibc dynamic chain (PT_INTERP → guest ld.so → libc) + seccomp
`RET_TRAP`→SIGSYS path translation all functional.

## 5. Gate 2 — `opencode --version` (the killer test) — **FAIL (2 attempts, stop rule honored)**

`/usr/bin/opencode`: 218,238,024 B static `ET_EXEC` AArch64, Bun v1.4.4 jsc standalone
executable. ELF layout (host-side parse of downloaded header): ph2 R-only 0x200000+~10 MB,
ph3 R+X .text ~70 MB, ph4 **R+W ~129 MB initialized data**, plus a **3,144-byte trailer
appended beyond the last PT_LOAD** (unmapped by any loader). `grep -c chunk-1v2383w9` = 211
hits in the file (chunk table references present in-image).

- **Attempt 1 (seccomp tier):** binary loads, Bun runtime starts, then:
  ```
  SyntaxError: Invalid character: '\0'
      at <parse> (/$bunfs/root/chunk-1v2383w9.js:18)
      at Ih (unknown)
      at <anonymous> (/$bunfs/root/opencode:3:3233)
  OPENCODE_RC=1
  ```
  `CNG_DEBUG=1` run (kept: `/tmp/chroot-ng-spike/opencode-debug-attempt1.log`, 26 lines):
  dispatched syscalls only — `rseq`→ENOSYS, `/proc/sys/vm/*`→EACCES, ioctls→ENOTTY,
  synthesized `/proc/self/maps` + `/proc/stat` reads, `mkdir …/root/.local/share/opencode/log`
  →EEXIST (fake-root tolerated, execution continued). **No openat/read of `/proc/self/exe`
  or of the binary itself appears** → Bun reads `$bunfs` chunk content from in-image data.
- **Attempt 2 (`-R` AoT svc-rewrite tier, every syscall dispatched):** identical failure,
  same error, same location → rules out "untrapped raw syscall" theories.
- **Mechanism (narrowed, not proven):** chunk *table* parses correctly (real chunk name,
  line number) but content is corrupted mid-chunk (error at **line 18**, i.e. ~17 lines of
  valid content precede the NUL) → partial in-image data corruption, pointing at chroot-ng's
  `ul_exec` loader mishandling this 218 MB jsc-standalone ELF (huge 129 MB RW segment /
  trailer interaction). Both attempts shared the same loader; `-R` does not change mapping.
- **Cross-backend baselines (same device, same session):**
  - LD_FAST harness: `Error: EEXIST: file already exists, mkdir '/tmp/opencode'` — JS code
    RAN (chunks parsed fine under `lib_ld_fast.so`), died later on an unhandled EEXIST;
    matches the known "forces PRoot fallback under LD_FAST" behavior.
  - PRoot bare harness (`lib_proot.so -0 -r <rootfs>`; needed `PROOT_TMP_DIR` set — same
    app-uid tmp issue as chroot-ng's TMPDIR): Bun v1.4.4 banner prints
    (`Linux Kernel v6.6.118 | glibc v2.43`, `Features: jsc standalone_executable`,
    re-exec args `--smol --user-agent=… --use-system-ca --no-warnings`), then
    `panic(main thread): abort() called` at ~14–16 ms, with and without `HOME=/root
    TMPDIR=/tmp`. (App-context PRoot runs opencode successfully per TASK-054 notes — the
    bare harness lacks the app's binds/env.)
- **Verdict leg:** chroot-ng fails exactly where LD_FAST fails (static/Bun class), i.e. it
  would not relieve the PRoot-fallback path the tablet-side opencode agent depends on.

## 6. Gate 2 — DNS — **PASS**

```
$ chroot-ng -u … -b <files>/fakefs/etc/resolv.conf:/etc/resolv.conf \
      -b <files>/fakefs/etc/hosts:/etc/hosts <rootfs> /usr/bin/getent ahostsv4 cloudflare.com
104.16.132.229  STREAM cloudflare.com
104.16.132.229  DGRAM
104.16.132.229  RAW
104.16.133.229  STREAM
104.16.133.229  DGRAM
104.16.133.229  RAW
GETENT_RC=0
```

## 7. Gate 2 — benchmarks (real time; bash `time` builtin; strictly serial)

| Test | PRoot (TASK-041) | LD_FAST measured | LD_FAST (TASK-041) | chroot-ng measured |
|---|---|---|---|---|
| `10x bash -c true` | 421 ms | 113 / 80 / 121 / 98 ms (runs 1–4) | 93 ms | **~113 ms median (98–121)** |
| `gcc -O2 hello.c -o hello` | 455 ms | **127 ms** | 115 ms | **275 ms** |
| run compiled binary | ✓ | — | ✓ (`HELLO_LD_FAST`) | **✓ `HELLO_CHROOT_NG`, RC=0** |

chroot-ng gcc time includes `cc1`/`as`/`collect2`/`ld` child spawns (all emulated
`execve`, M6 path). Positioning: **~2–3.7× faster than PRoot, ~1.4–2.2× slower than
LD_FAST**. LD_FAST same-session numbers reproduce TASK-041 → device conditions comparable.

## 8. Gate 3 — GPU / VA-API — **SKIPPED per instructions**

Condition was "if Gates 1–2 pass". Gate 2 failed its killer-test leg → Gate 3 not run.
(One command each if desired later: `eglinfo` with
`GALLIUM_DRIVER=kgsl MESA_LOADER_DRIVER_OVERRIDE=kgsl` and `vainfo --display drm
--device /dev/kgsl-3d0`, with `-b /dev/kgsl-3d0:/dev/kgsl-3d0` binds.)

## 9. Cleanup verification

- Device: `root/cng*`, `root/hello*`, `files/run_ldfast055.sh`, `files/cng055-tmp`,
  partial `cng-src.tar.gz` — all removed; guest `/root` empty; no `cng*`/`ldfast055*`
  leftovers in `files/`. Nothing was ever written to `/data/local/tmp`.
- Processes: no stray `chroot-ng`/broker processes (`ps` clean); live LD_FAST session
  tree (`lib_ld_fast.so` ×8+, u0_a446) alive and untouched.
- Host: `/tmp/chroot-ng-spike/` kept — `fake-chroot-ng/` (clone), `chroot-ng-device`
  (2,489,392 B device build), `opencode-debug-attempt1.log`, `opencode-head.bin`.

## 10. Verdict

**NO-GO for adoption as a PRoot replacement / LD_FAST alternative backend**, on two legs:

1. **Killer-test failure (Gate 2):** `opencode --version` (218 MB static Bun/jsc
   standalone) fails under chroot-ng on both translation tiers — in-image `$bunfs` chunk
   content corrupted mid-parse. This is the exact binary class that forces PRoot fallback
   under LD_FAST today, so chroot-ng would not remove that dependency. Upstream-reportable
   (early-development software per its own README; looks like a `ul_exec` loader gap for
   large jsc-standalone ELFs).
2. **Performance position:** even where it works (boot, shell, gcc, DNS), chroot-ng is
   ~1.4–2.2× slower than LD_FAST (113 vs ~80 ms; 275 vs ~127 ms) — it only beats PRoot.

**Positive findings worth keeping:**
- The approach is **viable on Android 16 / kernel 6.6**: seccomp install + `RET_TRAP`→SIGSYS
  + `execmem` userland loading all pass on-device (probe `LIKELY VIABLE`; boot + gcc +
  DNS + exec-compiled-binary all green).
- **W^X resolved without packaging changes:** a static freestanding binary execs directly
  from `filesDir` under `run-as` — no `jniLibs`, no `/data/local/tmp`, no APK reinstall.
  (Domain caveat C1 applies to the Zygote-filter coexistence question.)
- chroot-ng fills the "no-libc/preload-defeating binaries" niche *in principle*
  (static/Go/Rust/raw-syscall support is its design goal) — the opencode failure is a
  specific loader bug, not a platform incompatibility; worth re-testing after an upstream fix.
