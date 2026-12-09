# TASK-061 Evidence — LD_FAST Phase 3 Probe: FEX 2612 x86_64 on LD_FAST (2026-12-09)

Device: Xiaomi Pad 8 (`25097RP43G` / yupei), kernel 6.6.118 arm64 (Snapdragon 8s Gen 4),
wireless adb `100.78.140.111:39967` (port rotates; `adb connect` per session), pkg
`com.alw.workstation` (uid `u0_a446`/10446). User actively using the tablet: run-as only,
temp `files/t061/`, no install/restart/am start/input; session
`<rootfs>/usr/lib/libvfs_preload.so` never written (md5 `98d29d508529c94b4b4746037fb98ce3`
before = after, verified).

## Verdict

**BLOCKED** — x86_64 guest execution could not be completed. Two FEX-side blockers
(daemon lifecycle + SIGILL in the JIT path) plus one repo-side naming gap were pinned
with exact evidence. **LD_FAST's own machinery is exonerated**: the exec router
classified + routed the FEXServer spawn correctly (`kind=1 branch=loader` trace), no
seccomp trap interference was observed (SIGILL reproduces with the trap off), and the
FEXServer instability reproduces **without** LD_PRELOAD. The blockers live inside FEX
itself and in the repo's stale `FEXInterpreter` naming.

## 1. Artifact reality check (user-approved download deviated, then re-approved)

The originally approved `fex-2412-aarch64.tar.gz` **does not exist upstream**:

- `https://github.com/FEX-Emu/FEX/releases/download/v2412/fex-2412-aarch64.tar.gz` →
  **404** ("Not Found", 9 bytes).
- GitHub tag `FEX-2412` exists but carries **zero assets** — FEX-Emu has never published
  binary assets on GitHub releases (verified via releases API: `assets: 0` on all tags).
- fex-emu.com: no binary downloads (blog posts + PPA script only).
- The curated sha256 `d1f8a846…0a8b9` in `EmulatorRelease.kt:21–32` / TASK-060 evidence
  matches no real artifact — **the repo's release metadata is synthetic**.
- Real channel: FEX PPA `fex-emu/fex` on Launchpad (packages `fex-emu-armv8.0/8.2/8.4/wine`;
  published versions 2507/2601/2607/2612 — **no 2412**, not even superseded under probed
  names/versions/architectures).

**User decision (asked 2026-12-09): proceed with the official PPA build instead.**

| Item | Value |
|---|---|
| Artifact | `fex-emu-armv8.0_2612-1~n_arm64.deb` (Ubuntu Noble PPA build) |
| URL | `https://launchpadlibrarian.net/887815840/fex-emu-armv8.0_2612-1~n_arm64.deb` |
| Size | 3,389,614 bytes |
| sha256 (actual, computed) | `16bb7671509c67f0a92896f9fac53788f7cf9b702bcd16cf6cc4c553e16a7cfa` |
| Download note | Launchpad librarian 502/503-rate-limited the dev-host IP for ~25 min after a HEAD-probe storm; recovered on retry (background loop, attempt 1 of the retry window, 13:10) |

Deviations recorded: version **2612 ≠ 2412** (no official 2412 binary exists anywhere);
no pre-approved sha256 (actual computed above).

## 2. Archive contents + the FEXInterpreter naming gap (repo-side finding)

`.deb` = ar archive (`debian-binary`, `control.tar.zst`, `data.tar.zst`). Installed files
(from `md5sums`): `usr/bin/{FEX,FEXBash,FEXConfig,FEXGetConfig,FEXRootFSFetcher,FEXServer}`,
`usr/lib/aarch64-linux-gnu/fex-emu/{HostThunks,HostThunks_32}/*.so`,
`usr/share/fex-emu/{AppConfig,GuestThunks,...}`.

**There is no binary named `FEXInterpreter` in the package.** FEX-2612's CMake builds the
target from `Source/Tools/FEXInterpreter/FEXInterpreter.cpp` **under the name `FEX`**:

```cmake
add_executable(FEX
  FEXInterpreter.cpp
  AOT/AOTGenerator.cpp)
...
install(TARGETS FEX RUNTIME DESTINATION bin COMPONENT Runtime)
```
(`Source/Tools/FEXInterpreter/CMakeLists.txt` @ tag FEX-2612)

→ `usr/bin/FEX` (4,590,600 bytes, md5 `3decbced875050f4d8d2ce555dd9907f`) **is** the
interpreter. **Repo impact:** `EmulatorManager.kt:123` (`expectedBinaryName = "FEXInterpreter"`
name-scan) and `ProotRunner.kt:275` (`/opt/overlays/fex/active/bin/FEXInterpreter`)
reference the **legacy name** — installing a current FEX build through the overlay pipeline
would fail with "archive does not contain expected fex interpreter binary". Fix: accept
`FEX` (or both names) in the install scan + guest-path resolution.

## 3. ABI determination (AC-01)

`file` + `readelf` on both staged binaries:

```text
usr/bin/FEX:       ELF 64-bit LSB pie executable, ARM aarch64, dynamically linked,
                   interpreter /lib/ld-linux-aarch64.so.1, for GNU/Linux 3.7.0, stripped
                   DT_NEEDED: libstdc++.so.6, libm.so.6, libgcc_s.so.1, libc.so.6
usr/bin/FEXServer: ELF 64-bit LSB pie executable, ARM aarch64, same interpreter/stack
```

**glibc (not bionic, not static)** — interpreter `/lib/ld-linux-aarch64.so.1`, standard
glibc sonames only (no Ubuntu-private deps) → matches `EmulatorManager`'s GLIBC_AARCH64
requirement (`EmulatorManager.kt:150–167`). FEXServer md5 `3a0ed2c2a4fbcb685d18e933ca01f194`.

## 4. Staging (AC-02)

Temp `files/t061/` (run-as, md5-verified transfers): 8 repo source files @ `7becb6c`
(`vfs_exec_syscall.c` md5 `2e24ecaba7507a6054eb48f93a02cedb` = TASK-059 state) →
in-guest gcc build via `lib_ld_fast.so`: `SO_BUILD_RC=0`, `libvfs_t061.so` 154,504 bytes
(warnings = pre-existing `vfs_pty.c` baseline noise); `FEX` + `FEXServer` (chmod 755 —
files staged via `cat >` lack the exec bit; FEX execs FEXServer and EACCES'd without it);
minimal `fex-rootfs/{usr/lib,lib}` + `home/tmp` (HOME/TMPDIR for FEX config/socket);
x86_64 **static** test binary `t061_x86probe` (host `gcc -static -O2`, 880,344 bytes,
EM_X86_64, md5 `c30e8781c6d48ef8ab8f41d71c686f0f`) exercising uname/getcwd/openat/write/
read/getpid — no x86_64 rootfs download (per task constraint).

## 5. Probe results

### 5.1 FEXServer version leg (works)

```text
FEXServer --version  →  "FEX-Emu (2612)"   RC=0
```
Native execution under LD_FAST (loader-direct) confirmed. The `FEX` client itself has no
`--version`/`--help` (treats unknown args as programs via a shell fallback:
`--help: command not found`, RC=248) — version proven via FEXServer + package metadata.

### 5.2 Client-server wiring (works once PATH is fixed)

Initial failure: `Couldn't execute: FEXServer` → `FEXServerClient: Failure to setup client`
→ RC=255, identical with seccomp unset and =1. Diagnosis chain:

1. FEXServer was not staged → staged it (md5-verified). Still failed.
2. Staged files lacked +x (`cat >` transfers) → `chmod 755`. Still failed.
3. `ALW_EXEC_TRACE=1` showed **zero router lines** for the spawn → the spawn bypassed the
   execve hook... until:
4. **PATH fix**: FEX resolves FEXServer via a PATH lookup (execvp-style) — the harness
   PATH (`/usr/local/bin:/usr/bin:/bin`, the guest PATH) didn't contain FEX's bin dir.
   With `PATH=$D/fex/bin:...`, the router handled the spawn correctly:
   ```text
   pid=9235 path=.../fex/bin/FEXServer kind=1 target=... branch=inspect argv0=FEXServer
   pid=9235 path=.../fex/bin/FEXServer kind=1 target=... branch=loader
   ```
   (`kind=1` = DYNAMIC_ELF → native loader branch — LD_FAST machinery working as designed.)
   "Couldn't execute" disappeared.

### 5.3 FEXServer lifecycle instability (blocker B1)

- Standalone, no args: creates socket `0.FEXServer.Socket` (in TMPDIR), then **exits RC=0
  within 2 s** (clean exit, empty log).
- `--foreground --persistent 30/60`: **survived exactly once** (diag6, >10 s window), then
  died in 8+ subsequent attempts including a 6-retry supervisor loop (diag10: 6/6 died
  ≤2 s, empty logs) — verdict input `SERVER_UNSTABLE`.
- `--persistent` without a value → "option requires an argument"; other options:
  `--watch_fd`, `--wait_pipe`, `--foreground`, `--version`.
- **Attribution: not LD_FAST** — the same death occurs **without LD_PRELOAD** (pure
  loader-direct, diag11: `SERVER_DEAD_NO_PRELOAD`). FEX-side daemon lifecycle issue (or
  the server requires the client's `--watch_fd` spawn semantics that a standalone launch
  cannot reproduce).
- Consequence: the client's auto-spawn → connect races the server's death:
  `Couldn't connect to FEXServer socket 0.FEXServer.Socket 111` (ECONNREFUSED) ×5 →
  `Couldn't connect ... after launching the process` → `Failure to setup client` → RC=255.
  (Socket name is `{TMPDIR}/{id}.FEXServer.Socket`; client tries relative + full path.)

### 5.4 x86_64 guest execution: SIGILL (blocker B2)

In the one window where the server stayed alive (diag6): client connected (no connection
errors), then the **FEX client process crashed with SIGILL** — shell reported
`Illegal instruction`. Reproduced 2/2 (diag3b: seccomp unset; diag6: seccomp=1).

- **Not trap-caused**: SIGILL reproduces with the seccomp trap OFF (diag3b), and the
  trap's dispatch path (`vfs_seccomp_dispatch`) forges rc / translates paths — it never
  delivers SIGILL; no SIGSYS, no trap warnings at any stage.
- **Not router-caused**: router traced the spawn correctly; NO_PROOT at every stage
  (`ps` baseline/during/after).
- Points to **FEX's JIT/CPU-translation level on this device** (Snapdragon 8s Gen 4,
  kernel 6.6.118) — e.g. JIT-emitted instruction sequence unsupported on these cores, or
  CPU-feature detection misreading the environment under the LD_FAST loader. Root-causing
  requires FEX-side debugging (debug build, `FEX_JITFEATURES`/`FEX_DISASSEMBLE` knobs,
  feature-detection trace) — **out of scope** per the task's no-random-edits rule.
- The seccomp 0-vs-1 A/B for the SIGILL could not be completed as designed because B1
  kills the server before most client runs; the diag3b/diag6 pair (trap off vs on) covers
  the attribution question anyway.

### 5.5 What the guest probe never got to test

`uname`/`getcwd`/`openat` translation results were never produced (the client died at the
JIT stage before guest execution). The `NOT_IN_FAKEFS` artifact check confirmed no
stray writes. These remain open questions for the post-unblock retry.

## 6. Phase 3 blocker list (for the roadmap)

| # | Blocker | Side | Evidence |
|---|---|---|---|
| B1 | FEXServer 2612 does not stay alive under run-as/loader harness (silent RC=0/255 exits; `--persistent` unreliable; dies without preload too). Client auto-spawn+connect races it → RC=255. | FEX | §5.3 |
| B2 | SIGILL in the FEX client when executing x86_64 code (2/2 repro, seccomp-independent) — JIT/CPU-feature level on Snapdragon 8s Gen 4 / kernel 6.6.118. | FEX | §5.4 |
| B3 | Repo names the interpreter `FEXInterpreter`; current FEX releases name it `FEX` — overlay install scan + guest path would fail on a real install. Also: FEX 2612 needs co-located FEXServer **on PATH** (client spawns via PATH lookup). | repo | §2, §5.2 |

**LD_FAST-side status:** router/VFS/trap handled everything correctly (spawn routed
`kind=1 branch=loader`; zero trap interference; NO_PROOT throughout). No product code
changes were needed or made. Phase 3 implementation (router `EM_X86_64` detection →
FEX routing) remains blocked on B1/B2 resolving on the FEX side.

## 7. Device constraint compliance

- Run-as only, temp `files/t061/` (created, used, **removed**: `ls files/ | grep -c t061`
  = 0; fakefs tmp artifacts = 0; no leftover fex/proot processes).
- Session `<rootfs>/usr/lib/libvfs_preload.so` never written: md5 before = after =
  `98d29d508529c94b4b4746037fb98ce3` (verified at cleanup).
- No `adb install -r`, no session restart, no `am start`, no `input`; app/notes UI
  untouched throughout.
- Host temp (`/tmp/opencode/t061/`: deb, extracted tree, scripts, probe binary) removed
  after the run; all identifying values recorded in this file.
- Downloads: only the user-approved PPA deb (~3.4 MB). No large downloads.