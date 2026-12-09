# TASK-056 — LD_FAST / PRoot / chroot-ng Syscall & Runtime Compatibility Matrix (docs-only audit)

**Status:** Done (2026-12-09)
**Owner:** OpenCode / local Linux environment; harness: host repo audit only
**Branch:** `main`
**Write scope:** `docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`,
`TASKS.md`, `docs/tasks/TASK-056/**` only — **no Kotlin/C/shell source changes, no device probes,
no APK operations.**

## Purpose

Produce a complete syscall & runtime compatibility matrix comparing the three execution backends
— **PRoot** (`lib_proot.so`), **LD_FAST** (`libvfs_preload.so` + staged `ld-linux`), and
**chroot-ng** (`SECCOMP_RET_TRAP` → SIGSYS; TASK-055 spike) — across five areas:
(1) Path & Filesystem, (2) Process/Exec/Signals, (3) Sandbox/Namespace/Credentials,
(4) Sockets/IPC/PTY, (5) GPU/Media/Raw inline syscalls.

Every row specifies: PRoot coverage, LD_FAST current status (`Covered` / `Partial` / `Missing` /
`Bypassed by inline svc`) with exact source file reference, real-world app impact, and a closure
strategy (PLT hook in `libvfs_preload` vs selective `SECCOMP_RET_TRAP`→SIGSYS referencing
chroot-ng vs `FEX_ROOTFS`/fallback). The document ends with a prioritized **PRoot Deprecation
Roadmap** (Phase 1: remaining PLT/sandbox gaps; Phase 2: selective SIGSYS for inline `svc` /
opencode; Phase 3: FEX x86_64 on LD_FAST).

## Audit sources (read-only)

- `core/proot/native/ld_fast/vfs_core.c`, `vfs_fs_stat.c`, `vfs_exec_syscall.c`,
  `vfs_net_dns.c`, `vfs_pty.c`, `vfs_dri.c`, `vfs_internal.h`
- `core/proot/native/alw_vfs/libalw_vfs.c`, `core/proot/native/android_dri/android_dri.c`
- `core/proot/src/main/java/.../ProotRunner.kt`, `LdFastRunner.kt`,
  `shim/RiceShimGenerator.kt` (incl. generated `libnosandbox.c` source),
  `FuseSymlinkContributor.kt`, `SandboxIsolationContributor.kt`, `CorePinningContributor.kt`,
  `provisioning/ArchProvisioningScriptBuilder.kt`
- `core/session/src/main/java/.../EnvironmentGenerator.kt`, `model/StackProfile.kt`
- TASK-055 evidence: `docs/tasks/TASK-055/evidence/spike-log.md`,
  `docs/tasks/TASK-055/evidence/opencode-native-ldfast-probe-2026-12-08.md`
- `/tmp/chroot-ng-spike`: **not present on this host** — chroot-ng facts sourced from the
  TASK-055 evidence logs instead.

Full file/line audit snapshot: [evidence/audit-sources.md](evidence/audit-sources.md).

## Acceptance criteria

- [x] AC-01 — Matrix covers all five requested areas with the four required columns per row.
- [x] AC-02 — Every LD_FAST status cell carries an exact `file:line` source reference verified
      against the audited revision.
- [x] AC-03 — chroot-ng comparison grounded in TASK-055 evidence (NO-GO verdict + hybrid
      SIGSYS follow-up); absence of `/tmp/chroot-ng-spike` on this host disclosed.
- [x] AC-04 — Prioritized PRoot Deprecation Roadmap (Phases 1–3) with exit criteria.
- [x] AC-05 — Docs-only: no Kotlin/C/shell source modified; clean commit on `main`.

## Deliverable

[`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`](../../architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md)