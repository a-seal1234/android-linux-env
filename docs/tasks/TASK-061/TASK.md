# TASK-061 — LD_FAST Phase 3 Probe (Option a): FEXInterpreter x86_64 on LD_FAST + SIGSYS

**Status:** Done (registered + probe executed 2026-12-09; verdict **BLOCKED** — 2 FEX-side
blockers + 1 repo-side naming gap pinned with exact evidence; LD_FAST machinery exonerated)
**Owner:** OpenCode agent · **Branch:** `main` · **Device:** Xiaomi Pad 8, wireless adb
`100.78.140.111:39967` (port rotates; `adb connect` per session), kernel 6.6.118 arm64.
**Type:** Device probe (user-approved download; temp staging only — no UI changes, no APK
reinstall, no session restart).

## Goal

Execute the probe plan prepared by TASK-060 (evidence §4): determine whether
`FEXInterpreter` (FEX-Emu v2412, x86_64 → aarch64 dynamic translator) runs on the LD_FAST
native stack **without PRoot**, and record the verdict (GO / CONDITIONAL-GO / BLOCKED +
exact blockers) for matrix §10 Phase 3.

## User-approved scope delta (2026-12-09)

**Original approval:** download of `fex-2412-aarch64.tar.gz` (~28.4 MB) from
`https://github.com/FEX-Emu/FEX/releases/download/v2412/fex-2412-aarch64.tar.gz`,
expected sha256 `d1f8a846c2b18974a95a86a6833c8b4172f3e8432a5fa59b3c3b0f513f50a8b9`
(TASK-060 evidence §3 / `EmulatorRelease.kt:21–32`).

**Upstream verification (2026-12-09): the approved artifact does not exist.** The URL
returns 404 ("Not Found", 9 bytes); the GitHub tag `FEX-2412` exists but carries **zero
assets** (FEX-Emu has never published binary assets on GitHub releases); fex-emu.com has
no binary downloads (blog + PPA script only); the curated sha256 in `EmulatorRelease.kt`
matches no real artifact — the repo metadata is synthetic. Real channel: FEX PPA
`fex-emu/fex` on Launchpad (packages `fex-emu-armv8.0/armv8.2/armv8.4/wine`; published
versions 2507/2601/2607/2612 — **no 2412**, not even superseded under probed names).

**User decision (asked 2026-12-09): proceed with the official PPA build instead** —
`fex-emu-armv8.0_2612-1~n_arm64.deb` (~3.4 MB, Launchpad librarian
`https://launchpadlibrarian.net/887815840/…`) — extract + stage into temp `files/t061/`.
Recorded deviations: version **2612 ≠ 2412** (no official 2412 binary exists anywhere);
no pre-approved sha256 (actual sha256 computed + recorded in evidence). All other
TASK-060/059 device constraints remain in force: run-as only in temp paths; session
`<rootfs>/usr/lib/libvfs_preload.so` never overwritten (md5 `98d29d508529c94b4b4746037fb98ce3`);
no `adb install -r`, no session restart, no `am start`, no `input`.

## Plan

1. **Host:** download archive → SHA256 verify → inspect structure → `readelf -l/-d` +
   `file` on `FEXInterpreter` (glibc vs bionic vs static; DT_NEEDED/RPATH).
2. **Host:** compile a tiny x86_64 **static** test binary (no rootfs download):
   `uname()` (expect `x86_64`), `getcwd()`, `openat()`+`write()`+`read()`, exit codes —
   covers CPU emulation + VFS path surface in one shot.
3. **Device staging (`files/t061/`):** FEX interpreter (+ its `lib/` deps if dynamic),
   minimal `FEX_ROOTFS` dir tree, x86_64 test binary, temp `libvfs_preload.so` built
   in-guest from repo @ `7becb6c` (TASK-059 §4 pattern: guest gcc via `lib_ld_fast.so`).
4. **Probe 1:** `FEXInterpreter --version` / `--help` executed directly under LD_FAST
   (loader-direct, no PRoot), `ALW_LD_FAST_SECCOMP=0` **and** `=1`.
5. **Probe 2:** execute the x86_64 static binary via `FEXInterpreter` under LD_FAST +
   `ALW_LD_FAST_SECCOMP=1` (NO_PROOT): `uname -m` == `x86_64`?, openat/getcwd path
   translation behavior, RC. On failure: capture stderr/exit/signal, syscall triage
   (uname/personality/io_uring/userfaultfd/SIGSEGV-JIT/seccomp collision per matrix
   Phase 3 hints), `-DALW_SECCOMP_DEBUG` only if the trap is implicated.
   **2-attempt stop rule; no random code edits.**
6. **Cleanup:** remove `files/t061/` + host temp; confirm session `.so` md5 unchanged.
7. **Record:** evidence + verdict; matrix §10 Phase 3 status; TASKS.md; commit & push.

## Acceptance criteria

- [x] AC-01 — Archive SHA256 computed + recorded (`16bb7671…16a7cfa`, PPA deb — original
        2412 tarball proven nonexistent, user re-approved the substitute); ABI determination:
        **glibc aarch64 PIE** (`/lib/ld-linux-aarch64.so.1`, DT_NEEDED libstdc++/libm/
        libgcc_s/libc — no Ubuntu-private sonames) = matches `EmulatorManager` GLIBC_AARCH64
        rule. **Naming gap found:** no `FEXInterpreter` binary in current releases — the
        target built from `FEXInterpreter.cpp` is named **`FEX`** (CMake @ FEX-2612).
        Evidence §1–3.
- [x] AC-02 — x86_64 static test binary built on host (880 KB, EM_X86_64); staging complete
        (sources md5-verified, `libvfs_t061.so` built in-guest RC=0); Probe 1 executed:
        `FEXServer --version` → "FEX-Emu (2612)" RC=0; FEX client has no --help/--version
        (shell-fallback RC=248); seccomp 0/1 A/B recorded. Evidence §4–5.1.
- [x] AC-03 — Probe 2 executed to the exact-blocker boundary: client-server wiring works
        once FEX's bin dir is on PATH (router traced the spawn `kind=1 branch=loader`), but
        (a) FEXServer dies unpredictably under the harness (6/6 supervisor retries, dies
        **without preload too** → not LD_FAST) → client RC=255 ECONNREFUSED race; (b) in the
        one live-server window, x86_64 execution → **SIGILL** 2/2 repro (seccomp-independent
        → not trap-caused; JIT/CPU-level, FEX-side). uname/openat/getcwd never reached.
        Evidence §5.2–5.5.
- [x] AC-04 — Verdict **BLOCKED** + blocker table (B1 FEXServer lifecycle / B2 SIGILL JIT /
        B3 repo naming `FEXInterpreter`→`FEX` + PATH co-location); matrix §10 Phase 3 +
        TASKS.md updated. LD_FAST machinery exonerated (no product code changes).
- [x] AC-05 — Device constraints honored: `files/t061/` removed (grep counts 0), no leftover
        fex/proot processes, session `.so` md5 `98d29d508529c94b4b4746037fb98ce3` unchanged,
        no install/restart/am start/input; host temp removed; only the approved ~3.4 MB deb
        downloaded.

## Evidence

- [task-061-phase3-fex-probe-2026-12-09.md](evidence/task-061-phase3-fex-probe-2026-12-09.md)
  — artifact reality check + user re-approval, archive contents + naming gap, ABI tables,
  staging, full probe/diag chain (PATH discovery, router trace, server lifecycle, SIGILL
  attribution), blocker table, constraint compliance.