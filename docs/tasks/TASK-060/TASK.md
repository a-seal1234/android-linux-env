# TASK-060 — LD_FAST Phase 3 Spike: FEXInterpreter x86_64 on LD_FAST

**Status:** Done (registered + spike executed 2026-12-09; verdict **BLOCKED-ABSENT**)
**Owner:** OpenCode agent · **Branch:** `main` · **Device:** Xiaomi Pad 8, wireless adb
`100.78.140.111:39967` (port rotates; `adb connect` per session), kernel 6.6.118 arm64.
**Type:** Read-only feasibility spike (inventory → conditional probe → GO/NO-GO record).

## Goal

Determine whether the FEX-Emu interpreter (`FEXInterpreter`, x86_64 → aarch64 dynamic
translator) can execute x86_64 guest ELFs on the **LD_FAST native stack** (no PRoot in
the loop), and record the verdict + prerequisites in this task's evidence. This is
matrix §10 **Phase 3**: "x86_64 ELF detection / routing" (`e_machine == EM_X86_64` in the
exec router → route to `FEXInterpreter` with `FEX_ROOTFS`/thunk env).

## Repo inventory (read-only, done at registration)

| Fact | Source |
|---|---|
| Overlay store: `files/overlays/<engine>/<version>/` + `active` symlink + `active-overlay.txt` marker | `RuntimeDirectories.kt:16–18,44–45`; `EmulatorManager.kt:204–246` |
| Guest interpreter path: `/opt/overlays/fex/active/bin/FEXInterpreter` (bind mounts `:264–268`; legacy `/opt/fex/...`) | `ProotRunner.kt:258–290` |
| FEX env (only when `thunkLibsEnabled`): `FEX_THUNKHOSTPATH=/opt/overlays/fex/active/thunks/host`, `FEX_THUNKGUESTPATH=…/thunks/guest`, `FEX_ROOTFS=/opt/overlays/fex/active/rootfs` | `core/session/…/EnvironmentGenerator.kt:206–223` |
| Interpreter ABI requirement: 64-bit ARM **glibc** ELF (Bionic rejected), `bin/FEXInterpreter` located by name-scan | `EmulatorManager.kt:122–167`; `ElfAbiValidator` |
| Curated releases: `fex-2412` (sha256 `d1f8a846…0a8b9`, ~28.4 MB), `fex-2411` (`a4c7e63b…e19bb4f`, ~27.1 MB), `box64-0.3.2` (`c5b291a0…1ea2`, ~8.9 MB) | `EmulatorRelease.kt:19–58` |
| LD_FAST router today: `inspect_executable` classifies ELFCLASS64 aarch64 only — **no `e_machine` check**; x86_64 ELFs fall through to error/direct-exec | matrix §4 row "x86_64 ELF detection / routing"; `vfs_exec_syscall.c:24–96` |
| Phase 3 plan (matrix §10): `EM_X86_64` detection → route to FEXInterpreter with `FEX_ROOTFS`/thunk env mirroring `ProotRunner.kt:254–286`; uname/auxv notes | matrix §10 Phase 3 |

## Decision rule (user-specified)

1. **Inventory device (read-only, run-as):** is an FEX overlay installed
   (`files/overlays/fex/<version>/` with `bin/FEXInterpreter`)? Is there an x86_64 rootfs
   (`files/overlays/fex/…/rootfs`, or any x86_64 sysroot on device)?
2. **Absent →** record state + preparation checklist (what to install, from where, sizes,
   env the probe would need) in evidence and stop cleanly. **No large downloads.**
3. **Present →** probe: trivial x86_64 binary (`uname -m` or `/bin/true` inside the FEX
   rootfs) executed **without PRoot**, using the TASK-059 temp `.so` build
   (`libvfs_p2b.so`) + `ALW_LD_FAST_SECCOMP=1`.
4. **If broken →** diagnose with at most 2 attempts: `-DALW_SECCOMP_DEBUG` build, stderr
   capture, exit code/signal, syscall triage against the Phase 3 hints (uname, personality,
   io_uring, userfaultfd, SIGSEGV-JIT). **No random code edits.**

## Acceptance criteria

- [x] AC-01 — Device inventory complete: `files/overlays/{fex,box64}/` exist but are
        EMPTY (eager `ensureDirectoriesExist()` dirs); no `active-overlay.txt`; `find`
        over `files/` (maxdepth 6) finds no `FEXInterpreter`/`box64` binary;
        `files/rootfs/` = `archlinux-default` only (no x86_64 rootfs). Evidence §1.
- [x] AC-02 — Absence branch taken (per decision rule): state + concrete preparation
        checklist recorded (archive URLs + sha256 + sizes, install options a/b, rootfs
        verification step) + ready-to-run probe plan. Evidence §3–4. No probe executed,
        no downloads performed.
- [x] AC-03 — Verdict **BLOCKED-ABSENT** recorded; matrix §10 Phase 3 status line updated
        (status only — no implementation).
- [x] AC-04 — Device constraints honored: pure read-only inventory (zero device writes;
        `files/t060/` never created), session `.so` md5 `98d29d508529c94b4b4746037fb98ce3`
        unchanged (baseline = final), no install/restart/am start/input.

## Verdict (2026-12-09)

**BLOCKED-ABSENT.** The repo-side Phase 3 machinery is fully present and unit-tested
(overlay store, SHA256+ABI-validated install pipeline, guest interpreter path, FEX env
generation, Driver Store EMULATOR_OVERLAYS tab) — but **no FEX/box64 overlay version and
no x86_64 rootfs are installed on the device**, and the Driver Store UI has no emulator
install/download action wired (`installOverlayArchive` has no UI caller; the install
actions are Turnip-driver-only). Re-run the spike after the preparation checklist
(evidence §3): obtain `fex-2412-aarch64.tar.gz` (~28.4 MB, user approval required —
no-large-downloads rule), install per option (a) wire UI action or (b) manual staging,
verify whether the tarball ships a `rootfs/` tree, then execute the probe plan (evidence §4).

## Evidence

- [task-060-phase3-fex-spike-2026-12-09.md](evidence/task-060-phase3-fex-spike-2026-12-09.md)
  — device + repo inventory tables, verdict rationale, preparation checklist, probe plan,
  constraint compliance.