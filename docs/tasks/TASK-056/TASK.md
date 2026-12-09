# TASK-056 — LD_FAST / PRoot / chroot-ng Syscall & Runtime Compatibility Matrix (docs-only audit)

**Status:** Done (2026-12-09; Addendum A — vendored-binary intercept-set audit — 2026-12-09)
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
- [x] AC-06 (Addendum A) — Repo audited for vendored PRoot C sources; provenance of the
      prebuilt `lib_proot.so` established (upstream `bd5a5f6` + 2 in-repo patches, neither
      touching intercept tables); all intercept tables decoded from the unstripped binary
      (DWARF + data sections); matrix rows compared 1-to-1 and corrected; missing rows added
      with explicit Phase-2-SIGSYS vs pass-through/non-goal priorities.

## Deliverable

[`docs/architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md`](../../architecture/LD_FAST_SYSCALL_COMPATIBILITY_MATRIX.md)

## Addendum A — vendored `lib_proot.so` intercept-set audit (2026-12-09)

User-directed follow-up, same docs-only scope. Findings (full detail in matrix §12 and
[evidence/proot-binary-audit.md](evidence/proot-binary-audit.md)):

- **No PRoot C source in-repo** — only the prebuilt unstripped
  `core/proot/src/main/jniLibs/arm64-v8a/lib_proot.so` (sha256 `b5d6c467…dd45f`), built from
  `proot-me/proot` v5.4.0 @ `bd5a5f6` + the TASK-023 (SIGSYS suppression) and TASK-024
  (android_dri) patches per `core/proot/native/android_dri/README.md`; neither patch touches any
  intercept table (grep-verified).
- **Decoded tables** (DWARF + data sections, 38 CUs): `proot_sysnums` 85 syscalls + terminator
  (21 exit-stop), `fake_id0` 66 (all exit-stop; getgroups is a `/* TODO */` pass-through),
  `kompat` 34 and `portmap` 4 (both compiled in but **not enabled** by `ProotRunner`),
  `link2symlink` 15 (enabled by default via `storage.enableSymlink2File`), `sysnums_arm64`
  292-entry host-nr map (29 `PR_void` slots; nr ≥ 292 unmapped → `openat2`/`faccessat2` invisible
  to PRoot on aarch64), `PR_*` enum 435 entries (no `PR_openat2`/`PR_fchmodat2`/…; upstream
  master has since added only `fchmodat2`).
- **Matrix corrections applied**: `openat2` PRoot column `Full`→`Missing`; `getdents64`
  `Full`→mapped-but-not-intercepted; AF_UNIX row — PRoot translates `bind`/`connect` sockaddr
  but **not** `sendto`/`sendmsg`; `capset` → `fake_id0` EPERM→success; `truncate`/`ftruncate`
  nuance (`ftruncate` deliberately skipped by PRoot too); `mount`/`pivot_root`/`umount2`
  refinement; set* family emulation deltas.
- **New rows with explicit priorities** (matrix §12.4): `*xattr` family (parity — both cover the
  8 path syscalls; `f*` variants fd-based by design), `inotify_add_watch` (**Phase 1** PLT
  hook), `openat2` (**Phase 2** trap, nr 437 — not even PRoot-intercepted), `renameat2`/
  `statfs`/`utimensat` (PLT parity; nrs added to the Phase-2 trap set), `faccessat2` (LD_FAST
  439→48 remap beats PRoot's unmapped path — no action), legacy `utime`/`utimes`/`futimesat`
  (non-goal on aarch64 — glibc converts), `creat` (Phase 1 thin hook), `name_to_handle_at`
  (non-goal), fake_id0 family deltas (`setgroups`/`setfsuid`/`setfsgid` **Phase 1** cheap
  no-ops; `getgroups`/`sethostname`/`setdomainname`/`mknod` non-goals; chmod/chown EPERM-override
  parity + rwx-override divergence documented), AF_UNIX (LD_FAST superset — no action).
- **`link2symlink` deep-dive** (matrix §12.5): hardlink→`.l2s` symlink-chain conversion with
  encoded refcount + `st_nlink` spoof; enabled by default; LD_FAST has no equivalent —
  non-goal for the f2fs rootfs (native hardlinks work), TASK-037 engine extension only if
  shared-storage hardlink workflows appear.
- **Roadmap §10 updated**: Phase 1 items 9–12 added; Phase 2 trap set made explicit (arm64 nrs)
  + three SIGSYS-handler modes (path translation / result forging / success forging); Phase 3
  item 4 (`uname`/`personality`/auxv translation for FEX x86_64 guests).