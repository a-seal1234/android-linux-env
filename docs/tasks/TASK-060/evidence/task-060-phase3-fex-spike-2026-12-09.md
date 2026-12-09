# TASK-060 Evidence — LD_FAST Phase 3 Spike: FEXInterpreter on LD_FAST (2026-12-09)

Device: Xiaomi Pad 8 (`25097RP43G` / yupei), kernel 6.6.118 arm64, wireless adb
`100.78.140.111:39967` (port rotates; `adb connect` per session), pkg `com.alw.workstation`
(uid `u0_a446`/10446). User actively using the tablet: **run-as only, no session restart,
no `adb install -r`, no `am start`, no `input`**. This spike was **pure read-only
inventory** — nothing was written to the device (temp `files/t060/` was never created).

## Verdict

**BLOCKED-ABSENT** — the FEX overlay is not installed on the device and no x86_64 rootfs
exists, so the probe leg of the spike could not run. Per the user-specified decision rule
("absent → record state + preparation checklist and stop cleanly, no large downloads"),
the spike stops here. The repo-side machinery (overlay store, install/validate/activate
manager, guest interpreter path, FEX env generation, Driver Store UI tab) is fully present
and unit-tested — what is missing is purely the **installed artifact** on this device.

## 1. Device inventory (read-only, run-as, 2026-12-09)

```text
$ run-as … sh -c 'ls files/overlays/'          → box64  fex          (both EMPTY dirs)
$ run-as … sh -c 'ls files/overlays/fex/'      → (empty — no version dirs)
$ run-as … sh -c 'cat files/overlays/fex/active-overlay.txt'
                                               → NO_ACTIVE_MARKER
$ run-as … sh -c 'find files -maxdepth 6 -name FEXInterpreter -o -maxdepth 6 -name box64 -type f'
                                               → (no matches — no interpreter binary anywhere under files/)
$ run-as … sh -c 'ls files/rootfs/'            → archlinux-default   (aarch64 only — no x86_64 rootfs)
$ run-as … sh -c 'md5sum files/rootfs/archlinux-default/usr/lib/libvfs_preload.so'
        98d29d508529c94b4b4746037fb98ce3       ← session .so UNCHANGED (baseline = final)
```

Conclusion: zero FEX/box64 interpreter binaries, zero overlay versions, zero x86_64
sysroots on device. The empty `files/overlays/{fex,box64}/` dirs are created eagerly by
`RuntimeDirectories.ensureDirectoriesExist()` (`RuntimeDirectories.kt:60–62`) — they
prove the code path ran, not that anything was installed.

## 2. Repo inventory (read-only)

| # | Fact | Source |
|---|---|---|
| R1 | Overlay store layout `files/overlays/<engine>/<version>/` + `active` symlink + `active-overlay.txt` marker | `RuntimeDirectories.kt:16–18,44–45`; `EmulatorManager.kt:204–246` |
| R2 | Install pipeline: archive → unpack (tar.gz/tar.xz/zip/direct-bin) → locate `bin/FEXInterpreter` by name-scan → **SHA256 verify** → **ELF ABI validate (must be GLIBC aarch64; Bionic rejected)** → `manifest.json` → auto-activate if none | `EmulatorManager.kt:94–199` |
| R3 | Curated releases: `fex-2412` sha256 `d1f8a846c2b18974a95a86a6833c8b4172f3e8432a5fa59b3c3b0f513f50a8b9` (~28.45 MB, "Turnip Vulkan Thunks"), `fex-2411` sha256 `a4c7e63b84f2910d540291d90472e9a567c826d9715ecda06a4b3d881e19bb4f` (~27.1 MB), `box64-0.3.2` sha256 `c5b291a084ef7d87f73966fa19b0235d9472e811acb538e12187680bb4331ea2` (~8.9 MB); all from GitHub release URLs | `EmulatorRelease.kt:19–58` |
| R4 | Guest interpreter path `/opt/overlays/fex/active/bin/FEXInterpreter` (bind-mounted `:ro` from the overlay dir; legacy `/opt/fex/bin/FEXInterpreter`); PRoot hook via `-q <interpreter>` | `ProotRunner.kt:258–290` |
| R5 | FEX env generated **only when `profile.emulation.enabled && engine==FEX && thunkLibsEnabled`**: `FEX_THUNKHOSTPATH=/opt/overlays/fex/active/thunks/host`, `FEX_THUNKGUESTPATH=/opt/overlays/fex/active/thunks/guest`, `FEX_ROOTFS=/opt/overlays/fex/active/rootfs` | `core/session/…/EnvironmentGenerator.kt:206–223` |
| R6 | Manifest JSON schema (engine/version/displayName/interpreterRelativePath/sha256Checksum/abiType/hasThunkLibs/hasRootfsOverlay/installedAtEpochMs) | `EmulatorManifest.kt:10–52` |
| R7 | Unit tests cover install/activate/list/delete incl. ABI rejection | `EmulatorManagerTest.kt:90–214` |
| R8 | LD_FAST router today has **no `e_machine` check** — x86_64 ELFs are not classified/routed; Phase 3 item 1 is unimplemented | matrix §4 row; `vfs_exec_syscall.c:24–96` |
| R9 | Driver Store UI has an `EMULATOR_OVERLAYS` tab: lists curated releases + installed overlays, supports **activate/delete only — no emulator install/download action is wired** (`installOnlineRelease`/`importLocalDriver` are Turnip-driver-only; `EmulatorManager.installOverlayArchive` has no UI caller) | `DriverStoreViewModel.kt:22–24,57–111,144–222` |

## 3. Preparation checklist (what a future session needs before re-running the probe)

1. **Obtain the FEX archive** (user decision required — sizes below are from R3; the
   no-large-downloads rule means this step needs explicit user approval or an in-app path):
   - `fex-2412-aarch64.tar.gz` (~28.4 MB) from
     `https://github.com/FEX-Emu/FEX/releases/download/v2412/fex-2412-aarch64.tar.gz`,
     expected sha256 `d1f8a846…0a8b9` (R3).
2. **Install into the overlay store** — either:
   - (a) **Wire an install action** in `DriverStoreViewModel` (EMULATOR_OVERLAYS tab):
     download → `EmulatorManager.installOverlayArchive(engine="fex", version, file,
     expectedSha256)` (R2 does SHA256 + ABI validation + manifest + auto-activate); or
   - (b) **Manual staging** (no code change): place/extract the archive under
     `files/overlays/fex/fex-2412/`, confirm `bin/FEXInterpreter` is a GLIBC aarch64 ELF
     (R2 rules), write `manifest.json` per R6 schema, then create `active-overlay.txt`
     (content `fex-2412`) + `active` symlink (R1).
3. **x86_64 rootfs**: `FEX_ROOTFS` points at `/opt/overlays/fex/active/rootfs` (R5) and the
   manifest carries `hasRootfsOverlay` — **verify whether the official release tarball ships
   a `rootfs/` tree**; if not, an x86_64 sysroot must be provided separately (this is the
   genuinely large artifact — do not fetch without user approval).
4. **Re-run the spike** (probe plan, §4) — still read-only apart from temp `files/t060/`.

## 4. Probe plan (ready to execute once §3 is satisfied — for the next session)

Goal: prove/disprove that `FEXInterpreter` runs x86_64 guest code on the LD_FAST native
stack **without PRoot**. Note the router cannot route x86_64 yet (R8) — so the spike
execs the interpreter **directly** through the native loader, not via `route_exec`:

1. Rebuild the temp `.so`/probe set in `files/t060/` mirroring TASK-059 §4 (guest gcc via
   `lib_ld_fast.so`; session `.so` read-only) — only if a preload is needed for the run;
   the bare-FEX probe may need **no** VFS preload at all (FEX translates guest syscalls;
   no path translation is required for `uname -m`/`/bin/true`).
2. Exec: `lib_ld_fast.so --library-path <overlay>/lib --argv0 <overlay>/bin/FEXInterpreter
   <overlay>/bin/FEXInterpreter <x86_64-rootfs>/bin/true` (or `uname -m`), with
   `FEX_ROOTFS`/`FEX_THUNKHOSTPATH`/`FEX_THUNKGUESTPATH` per R5 (guest-side paths — the
   probe runs host-side, so map to the real `files/overlays/fex/active/…` locations or
   run inside the PRoot session where those guest paths exist).
3. Success = RC 0 + expected stdout (`x86_64` from uname / exit 0 from true).
4. Failure triage (2-attempt rule, matrix §10 Phase 3 hints): capture stderr/exit/signal;
   check `personality`, `io_uring`, `userfaultfd` (FEX JIT needs execmem/`userfaultfd` on
   some kernels), SIGSEGV-JIT patterns; `-DALW_SECCOMP_DEBUG` only if the seccomp trap is
   implicated (it should not be — FEX makes host syscalls from aarch64 code, which the
   trap ALLOWs by design).
5. If GO: the Phase 3 **implementation** task (router `EM_X86_64` detection + env passthrough
   + uname/auxv translation, R8 + matrix items 1–4) is the follow-up.

## 5. Device constraint compliance

- Read-only inventory only (`ls`/`cat`/`find`/`md5sum` via run-as); **no device writes at
  all** — temp `files/t060/` never created, nothing to clean.
- Session `.so` md5 before = after = `98d29d508529c94b4b4746037fb98ce3` (verified in §1).
- No `adb install -r`, no session restart, no `am start`, no `input`; app/notes UI untouched.
- No large downloads performed (per rule); sizes/URLs recorded for the user's decision.