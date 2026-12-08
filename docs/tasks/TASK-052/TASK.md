# TASK-052 — Shizuku 1-Tap Auto-Setup / Auto-Heal Permissions & Storage Wiring Persistence

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Android privileged-companion integration, permission auto-heal, guest storage wiring persistence
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Unassigned / local Linux environment (`adb` device harness when claimed)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `docs/tasks/TASK-052/**` and `TASKS.md` for registration; implementation scope in §6.
**Risk:** Medium
**Priority:** **P1**
**Status:** **Planned** — spec registered 2026-12-08; not claimed. See the [board](../../../TASKS.md).
**Depends on:** [TASK-014](../TASK-014/TASK.md) (Shizuku companion & phantom process fix),
[TASK-027](../TASK-027/TASK.md) (`AlwKeyInterceptService` / accessibility key interception).

**Verification target:** Xiaomi Pad 8 (Snapdragon 8s Gen 4 / Adreno 825, HyperOS 2/3, non-root) with and without Shizuku active, plus a fresh-rootfs provisioning run and an existing-rootfs session init.

---

## 1. Problem Statement

Setting the workstation up on a new install (or after a HyperOS update / app reinstall) still needs
manual ADB work: storage access, secure settings, accessibility, battery whitelisting and HyperOS
gesture conflicts are not self-healing, and the guest's home-directory storage wiring + file-picker
bookmarks are not persisted by provisioning or session init. The result is a device that "works"
only until the next reboot/reinstall, with `/home/alw/Downloads` etc. missing or disconnected from
`/sdcard`, and GTK/KDE file pickers not showing the shared storage places.

This task makes the Shizuku-active path a **1-tap (and auto-heal) setup**, and makes the storage
wiring part of provisioning/session init so fresh rootfs installs inherit it automatically. The
non-root/no-Shizuku invariant stays: without Shizuku the app still runs and simply reports what
could not be applied.

## 2. Current state (2026-12-08 repo audit)

- `app/src/main/AndroidManifest.xml` currently declares `POST_NOTIFICATIONS` (line 10),
  `MANAGE_EXTERNAL_STORAGE` (line 11) and `WRITE_SECURE_SETTINGS` (line 20);
  `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS` and `RECORD_AUDIO` are **not** declared (grep: 0 matches).
- `core/proot/src/main/java/com/alw/workstation/core/proot/shizuku/ShizukuCompanionManager.kt`
  already implements the Shizuku lifecycle/permission state and `applyPhantomProcessBypass()`:
  `device_config set_sync_disabled_for_tests persistent`,
  `device_config put activity_manager max_phantom_processes 2147483647`,
  `dumpsys deviceidle whitelist +<package>`, and appops `RUN_IN_BACKGROUND` /
  `RUN_ANY_IN_BACKGROUND allow`. It does **not** yet apply storage appops, grant
  `WRITE_SECURE_SETTINGS`, enable the accessibility service, request battery-optimization
  exemption, or touch HyperOS three-finger gesture settings.
- `app/src/main/java/com/alw/workstation/service/AccessibilityHealer.kt` holds the existing
  ADB/Shizuku instructions for `WRITE_SECURE_SETTINGS` and
  `settings put secure enabled_accessibility_services …`; `AlwKeyInterceptService` is the
  session-scoped accessibility service (TASK-027).
- `core/proot/src/main/java/com/alw/workstation/core/proot/storage/StorageBridgeManager.kt` binds
  `/storage/emulated/0` into the guest and masks `Android/data`/`Android/obb`; nothing creates
  `/home/alw/{Downloads,Documents,Movies,Pictures,DCIM,Music,Storage}` symlinks, and no GTK
  (`~/.config/gtk-3.0/bookmarks`) or KDE (`~/.local/share/user-places.xbel`) bookmark generation
  exists (grep: 0 matches). The user's dotfiles must never be destructively overwritten
  (AGENTS.md non-destructive invariant).

## 3. Phases

### Phase 0 — Audit and command matrix (read-only)

- Audit manifest permissions, Shizuku state machine/UI actions, `AccessibilityHealer`, and
  provisioning/session-init storage code.
- Build an explicit command matrix for every privileged operation with its readback check and
  failure mode: `appops set … MANAGE_EXTERNAL_STORAGE allow`,
  `pm grant … WRITE_SECURE_SETTINGS`, accessibility service enable,
  phantom-process-killer disable, `dumpsys deviceidle whitelist +com.alw.workstation`,
  and HyperOS three-finger gesture disable
  (`settings put system enable_three_gesture 0`,
  `three_gesture_horizontal_ltr none`, `three_gesture_horizontal_rtl none`).
- Record which commands are Android-generic vs HyperOS-specific, and what happens on
  non-HyperOS devices (must be a no-op with a clear message, not an error loop).

### Phase 1 — Permissions 1-tap / auto-heal

- Declare the required permissions in the manifest (`MANAGE_EXTERNAL_STORAGE`,
  `WRITE_SECURE_SETTINGS`, `POST_NOTIFICATIONS`, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`,
  `RECORD_AUDIO`) and wire the runtime-request flows that need them
  (`POST_NOTIFICATIONS`, battery-optimization intent, storage settings intent, microphone).
- Extend `ShizukuCompanionManager` with one idempotent `applyFullSetup()` (or equivalent) that
  runs the matrix only when Shizuku is `READY` with permission granted, logs each exit code,
  reads each setting back, and returns a per-item result model.
- Add the Dashboard 1-tap action and an **auto-heal** trigger on Shizuku binder/permission
  availability (rate-limited, no loop, no repeated toast spam); keep the existing phantom-process
  bypass behaviour and its readback.
- Without Shizuku: surface the existing manual ADB instructions, never block app usage.

### Phase 2 — Storage wiring and bookmarks persistence

- Create `/home/alw/{Downloads,Documents,Movies,Pictures,DCIM,Music,Storage}` →
  `/sdcard/*` symlinks idempotently in **provisioning** and in **session init** (so both fresh
  rootfs and existing rootfs get them).
- Non-destructive rules: create only when absent or already the expected symlink; if a real
  directory/file exists, leave it untouched and report it; never delete user data.
- Generate/merge GTK bookmarks (`~/.config/gtk-3.0/bookmarks`) and KDE
  `~/.local/share/user-places.xbel`, preserving any user-authored entries and only adding the
  shared-storage places.
- Keep the wiring in the existing provisioning/session-init owner files (see §6), not in a new
  parallel mechanism.

### Phase 3 — Verification and regression

- Verify on a fresh rootfs and on the existing rootfs, before/after reboot and app restart.
- Verify the Shizuku path with Shizuku active and the degraded path without it.
- Run `./gradlew test assembleDebug` and a live session launch regression.

## 4. Acceptance Criteria

| ID | Criterion | Gate |
|---|---|---|
| **AC-01** | `AndroidManifest.xml` declares `MANAGE_EXTERNAL_STORAGE`, `WRITE_SECURE_SETTINGS`, `POST_NOTIFICATIONS`, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`, `RECORD_AUDIO`, with runtime-request handling for the runtime permissions | host |
| **AC-02** | With Shizuku active, one Dashboard tap applies the full matrix (storage appop, `WRITE_SECURE_SETTINGS`, accessibility enable, phantom-process bypass, deviceidle whitelist, HyperOS gesture disable); every item is read back and shown with pass/fail; re-running is idempotent | on-device |
| **AC-03** | Auto-heal re-applies missing items when Shizuku becomes available after a reboot/update, rate-limited, without user interaction or loops; without Shizuku the app still runs and shows the manual instructions | on-device |
| **AC-04** | All seven `/home/alw/*` → `/sdcard/*` symlinks exist after fresh provisioning and after session init on an existing rootfs; reruns are idempotent; existing real user directories/files are never modified or deleted | on-device + unit |
| **AC-05** | GTK bookmark file and KDE `user-places.xbel` contain the shared-storage places after provisioning/session init, and pre-existing user entries are preserved | on-device + unit |
| **AC-06** | The settings persist across app restart/reboot (three-finger gestures stay disabled on HyperOS, battery whitelist and storage access stay granted), with readback evidence | on-device |
| **AC-07** | No regression: live Hyprland/`LD_FAST` session boots; `./gradlew test assembleDebug` 100 % green | host + on-device |

## 5. Risks & mitigations

- **Privileged commands differ across HyperOS/Android versions** — readback after every write,
  tolerate unknown settings keys as no-ops on non-HyperOS, and never retry in a tight loop.
- **Auto-heal could fight the user or run repeatedly** — explicit state transition trigger,
  debounce/rate limit, and a visible per-item result instead of silent writes.
- **Destructive storage wiring** would violate the project's non-destructive invariant — the
  merge/create-only policy in Phase 2 is mandatory; unit tests cover the "real dir exists" case.
- **Shizuku permission can be revoked mid-run** — treat every command failure individually,
  keep partial results, and do not mark the whole setup successful.
- **Accessibility enablement can conflict with the user's other services** — parse and preserve
  the existing `enabled_accessibility_services` list instead of replacing it.
- **Manifest permission additions can trigger store/HyperOS review prompts** — declarative
  permissions only, no new dangerous runtime request without UI.

## 6. Allowed Files (write scope)

- `app/src/main/AndroidManifest.xml` (permission declarations only)
- `app/src/main/java/com/alw/workstation/ui/dashboard/` (1-tap / auto-heal UI + ViewModel)
- `app/src/main/java/com/alw/workstation/service/AccessibilityHealer.kt`
- `core/proot/src/main/java/com/alw/workstation/core/proot/shizuku/` (`ShizukuCompanionManager.kt`,
  `ShizukuState.kt`, shell-runner files)
- `core/proot/src/main/java/com/alw/workstation/core/proot/storage/StorageBridgeManager.kt`
  (or the existing provisioning/session-init owner of the guest home wiring)
- `core/proot/src/main/java/com/alw/workstation/core/proot/provisioning/ArchProvisioningScriptBuilder.kt`
  (storage symlinks/bookmarks only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/shim/RiceShimGenerator.kt`
  (session-init wiring only, if that is the existing owner)
- Tests: `app/src/test/**`, `core/proot/src/test/**`
- `docs/tasks/TASK-052/**`, `TASKS.md`

Out of scope: changing the phantom-process mechanism itself (TASK-014 owns it), the key-intercept
service implementation (TASK-027 owns it), and any host-side kernel/root change.

## 7. Evidence

- `docs/tasks/TASK-052/evidence/` — created when the task runs: manifest audit, command matrix,
  readback logs, storage/bookmark verification on fresh and existing rootfs, and the gate runs.
  No evidence exists yet; registration is planning-only.

## 8. History

- **2026-12-08** — Registered (planning-only, no device probes, no source changes) from the
  recurring manual-permission and storage-wiring gaps on fresh installs. Status **Planned
  (P1, Medium Risk)**; depends on TASK-014 and TASK-027.
