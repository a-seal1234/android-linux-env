# TASK-053 — Non-Root USB Serial Passthrough (`UsbManager` + RFC2217 / Virtual `/dev/ttyUSB0`)

**Epic:** [EPIC-ALW-P2 — Phase 2](../../initiatives/android-linux-workstation/epics/phase-2-wayland-turnip-compositor/EPIC.md)
**Initiative:** [Android Linux Workstation](../../initiatives/android-linux-workstation/INITIATIVE.md)
**Task type:** Android USB host integration + guest serial device virtualization (`LD_FAST`)
**Board:** [Central task board](../../../TASKS.md) is the workflow-status source.
**Owner / harness:** Unassigned / local Linux environment (`adb` device harness when claimed)
**Planning workspace / branch / base:** `/media/DATA/project/android-linux-env` / `main`
**Write scope:** `docs/tasks/TASK-053/**` and `TASKS.md` for registration; implementation scope in §6.
**Risk:** Medium
**Priority:** **P2**
**Status:** **Planned** — spec registered 2026-12-08; not claimed. See the [board](../../../TASKS.md).
**Depends on:** [TASK-041](../TASK-041/TASK.md) (`LD_FAST` execution profile / `libvfs_preload`).

**Verification target:** Xiaomi Pad 8 (Snapdragon 8s Gen 4 / Adreno 825, HyperOS, non-root) with a
USB-C OTG adapter and real serial boards (ESP32 and/or Arduino Uno/Nano), live Hyprland `LD_FAST`
session.

---

## 1. Problem Statement

There is no non-root path for the guest Linux environment to talk to USB serial hardware. Flashing
an ESP32/Arduino, using `picocom`/`screen`, or running `arduino-cli`/PlatformIO from the workstation
currently has no host bridge and no `/dev/ttyUSB0` inside the guest. The goal is to expose the
Android USB device to the guest **without root**, first as a standard RFC2217 serial-over-TCP
endpoint (works with `pyserial`, `esptool`, PlatformIO), and optionally as a virtual POSIX
`/dev/ttyUSB0` for tools that insist on a device node.

## 2. Current state (2026-12-08 repo audit)

- No USB serial code exists: grep for `UsbManager`, `usb-serial`, `RFC2217`, `ttyUSB` across
  Kotlin/C sources returns 0 relevant matches. There is no USB host manifest entry, no device
  permission receiver, and no serial dependency.
- `LD_FAST` runs guest processes natively with `libvfs_preload.so`; `core/proot/native/ld_fast/`
  already owns the file/PTY syscall interception surface (`vfs_*.c`, `vfs_internal.h`,
  `vfs_pty.c` for terminal ioctls), which is the natural place for a virtual `/dev/ttyUSB0` in
  Phase 2.
- PRoot (`lib_proot.so`) is the fallback execution backend; a host TCP loopback endpoint works
  for both backends because the guest shares Android's network namespace.
- The Pad 8 supports USB host via USB-C OTG (to be confirmed during Phase 0 with a real adapter
  and device before implementation).

## 3. Phases

### Phase 0 — Feasibility and device audit

- Confirm USB host/OTG enumeration on the Pad 8 (`UsbManager.getDeviceList()`, VID/PID of the
  attached serial chip, permission prompt), and the guest loopback reachability of a host TCP
  listener.
- Audit `usb-serial-for-android` driver coverage for CP210x, CH340, FTDI, PL2303, CDC-ACM against
  the boards on hand; record firmware quirks (DTR/RTS reset timing for ESP32/Arduino).
- Decide the socket protocol framing for Phase 2 and whether Phase 2 is in scope or deferred.

### Phase 1 — Host bridge + RFC2217 server

- Add USB host declarations/device filters and permission handling (`UsbManager.requestPermission`
  with a `PendingIntent` broadcast receiver); attach/detach must be safe with no device present.
- Integrate `usb-serial-for-android` and open the detected port with the requested line settings.
- Implement a local RFC2217 server bound to `127.0.0.1:2217` (telnet COM-port option 44):
  baud rate, data bits, parity, stop bits, flow control, DTR/RTS, BREAK, and line-state
  notifications. Loopback-only bind; no unauthenticated external exposure.
- Lifecycle: start/stop with the workstation session (or an explicit UI toggle), clean teardown
  on USB detach, and no leaked threads/sockets.
- Verify ESP32/Arduino auto-reset flashing through `esptool`/PlatformIO (DTR/RTS sequence) and a
  plain `pyserial` RFC2217 round-trip.

### Phase 2 (optional, may be deferred) — Virtual `/dev/ttyUSB0`

- Intercept `open`/`close`/`read`/`write`/`poll`/`fcntl` and `ioctl(TCGETS, TCSETS, TCSETSW,
  TCSETSF, TIOCMGET, TIOCMSET, TIOCMBIS, TIOCMBIC)` for `/dev/ttyUSB0` in `libvfs_preload`,
  bridging to `$XDG_RUNTIME_DIR/alw-serial0.sock` with a framed request/response protocol and
  emulated termios/control-line state.
- Export the socket path from the existing `LD_FAST` env wiring; kill switch to restore the
  current `ENOENT` behaviour.
- Verify `picocom`, `screen` and `arduino-cli` against the virtual node.

### Phase 3 — Verification and regression

- Functional matrix: flash + monitor ESP32, flash Arduino, `pyserial` RFC2217, detach/re-attach,
  no-device start.
- Regression: Hyprland/`LD_FAST` session boot, PTY/terminal behaviour, `./gradlew test
  assembleDebug` green.

## 4. Acceptance Criteria

| ID | Criterion | Gate |
|---|---|---|
| **AC-01** | With a USB serial device attached, the app requests and handles USB permission; attach/detach and "no device" states are safe and leak-free | on-device |
| **AC-02** | RFC2217 server on `127.0.0.1:2217` honours baud rate and DTR/RTS; `esptool`/PlatformIO can flash an ESP32 and an Arduino through it end-to-end | on-device |
| **AC-03** | `pyserial` (`rfc2217://127.0.0.1:2217`) round-trips data and line settings; `picocom`/`screen` over the endpoint work for interactive use | on-device |
| **AC-04** | (Phase 2, only if not deferred) virtual `/dev/ttyUSB0` open/ioctl/read/write routes to `$XDG_RUNTIME_DIR/alw-serial0.sock`; `arduino-cli`/`picocom`/`screen` work; kill switch restores `ENOENT`; otherwise recorded as **Deferred** with reason | on-device |
| **AC-05** | No regression: live Hyprland/`LD_FAST` session and terminal PTY behaviour intact; `./gradlew test assembleDebug` 100 % green | host + on-device |

## 5. Risks & mitigations

- **USB-C OTG/power and chip quirks on the Pad 8** — Phase 0 hardware probe first; record the
  exact adapter/chip; do not implement against an unverified enumeration path.
- **RFC2217 incompatibility with tools' expectations** (flow control, break, DTR/RTS timing) —
  implement the standard option set and verify with real `esptool` auto-reset, not only a mock.
- **Virtual tty in the preload is invasive** (High-risk *code* inside a Medium task) — keep it
  Phase 2/optional behind a kill switch, bounded to `/dev/ttyUSB0`, and re-run the PTY regression
  set before enabling.
- **USB permission/lifecycle leaks** (receiver, socket, threads) — explicit teardown paths and a
  detach test.
- **Security exposure** — loopback bind only; never expose the serial endpoint on `0.0.0.0`.
- **Dependency risk** (`usb-serial-for-android`) — pin the version, verify license and
  reproducibility in the Gradle catalog.

## 6. Allowed Files (write scope)

- `app/src/main/AndroidManifest.xml` (USB host feature/filters, receiver/service as needed)
- `app/build.gradle.kts` / `gradle/libs.versions.toml` (serial dependency only)
- `app/src/main/java/com/alw/workstation/serial/` (new bounded package: USB permission bridge,
  RFC2217 server, session lifecycle)
- `app/src/main/java/com/alw/workstation/ui/dashboard/` (toggle/status UI, minimal)
- `core/proot/native/ld_fast/` — `vfs_*.c`, `vfs_internal.h`, `build_vfs_preload.sh`
  (Phase 2 virtual tty only)
- `core/proot/src/main/java/com/alw/workstation/core/proot/LdFastRunner.kt` /
  `core/session/src/main/java/com/alw/workstation/core/session/EnvironmentGenerator.kt`
  (socket-path env wiring only)
- Tests: `app/src/test/**`, `core/proot/src/test/**`
- `docs/tasks/TASK-053/**`, `TASKS.md`

Out of scope: root access, kernel modules, changes to `bridge/wayland/**`, and any non-serial USB
class support.

## 7. Evidence

- `docs/tasks/TASK-053/evidence/` — created when the task runs: USB enumeration logs, RFC2217
  session captures, flash logs, virtual-tty verification and the gate runs. No evidence exists
  yet; registration is planning-only.

## 8. History

- **2026-12-08** — Registered (planning-only, no device probes, no source changes) from the
  missing non-root USB serial path. Status **Planned (P2, Medium Risk)**; depends on TASK-041.
