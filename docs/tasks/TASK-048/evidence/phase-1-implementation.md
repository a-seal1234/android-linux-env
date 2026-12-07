# TASK-048 Phase 1 — Host daemon implementation (Option 1) evidence

**Date:** 2026-12-07. **Device:** Xiaomi Pad 8 (`d370854b`, USB). **Branch:** `main`.

## Daemon NDK cross-build

- Repo pins NDK `29.0.14206865` via `scripts/build-ndk.sh` (API=29, triple `aarch64-linux-android29`, `-lmediandk -llog -landroid`).
- Host NDK is **r27d `27.3.13750724`** (not r27c as originally stated; record the actual version). Override `ANDROID_NDK_HOME`:
  `ANDROID_NDK_HOME=/home/seal/toolchain/android-sdk/ndk/27.3.13750724 bash scripts/build-ndk.sh`
- Build warning: "NDK 27.3.13750724 found, project pins 29.0.14206865" (non-fatal; build proceeds).
- Output: `build/termux-va` + `build/tva-probe`. `file` → ELF aarch64 PIE, interpreter `/system/bin/linker64`, Android 29, NDK r27d, not stripped.

## `readelf -d` on packaged `lib_termux_va.so`

NEEDED entries (zero Termux `$PREFIX` deps):
```
libmediandk.so
liblog.so
libandroid.so
libdl.so
libc.so
```
FLAGS: `BIND_NOW` + `NOW` (PIE). Note: `libandroid.so` is an extra dep vs the user's expected list (`libc.so`, `libmediandk.so`, `liblog.so`, `libm.so`, `libdl.so`); no `libm.so` (statically linked / folded into libc). All are standard Android system libs — safe to package as a jniLibs executable.

## jniLibs packaging

- `core/proot/src/main/jniLibs/arm64-v8a/lib_termux_va.so` — daemon binary copied, **48200 B**, chmod 755.
- APK stores it as `lib/arm64-v8a/lib_termux_va.so` (**41608 B** compressed) alongside `lib_ld_fast.so`, `lib_proot.so`. Exec'd via absolute path from app `nativeLibraryDir` (W^X-compliant, read-only system dir).

## Build/test gate

- `./gradlew test assembleDebug` → **BUILD SUCCESSFUL** (229 tasks).
- 51 test XMLs → **tests=295, failures=0, errors=0** (100% green).
- APK `app/build/outputs/apk/debug/app-debug.apk` (**31071881 B**) contains `lib_termux_va.so` (41608 B), `lib_ld_fast.so`, `lib_proot.so`.

## On-device install

- `adb install -r app-debug.apk` → **Success** (Streamed Install). Device SDK 36.
- Device native lib dir after reinstall: `/data/app/~~1A3CT8E2bjlym5pwO5Kvdw==/com.alw.workstation-n0jRDszErR-XLJ4KGStRmQ==/lib` (dumpsys `legacyNativeLibraryDir`); `dataDir=/data/user/0/com.alw.workstation`.

## Daemon direct socket test (run-as)

- Command: `run-as com.alw.workstation sh -c 'export TERMUX_VA_SOCKET_DIR=/data/data/com.alw.workstation/files/fakefs/tmp/termux-va; nohup <nativeLibPath>/lib/arm64/lib_termux_va.so >/dev/null 2>&1 & sleep 4; ls -la .../termux-va/'`
- Result: socket **created** — `files/fakefs/tmp/termux-va/` contains `termux-va.sock` (socket, `srw-rw-rw-`, uid u0_a446) + `termux-va.sock.lock`. Daemon pid 18586 (started 13:43) alive.

## Code wiring (Option 1)

- `TermuxVaDaemonManager.kt` (new, in `core:session`): constructor `(daemonBinaryPath, socketDir, processStarter, gracePeriodMs=1200, sleeper, socketPoller)`; companion consts `SOCKET_NAME="termux-va.sock"`, `GUEST_SOCKET_PATH="/tmp/termux-va/termux-va.sock"`, `SOCKET_DIR_ENV="TERMUX_VA_SOCKET_DIR"`, `SOCKET_WAIT_TIMEOUT_MS=3000`. `start()` idempotent (exports `TERMUX_VA_SOCKET_DIR=socketDir.absolutePath`, polls socket); `stop()` two-stage terminate (`destroy` → `waitFor(gracePeriodMs)` → `destroyForcibly`) + purges socket file. No `pid()` references (avoided unresolved-reference errors).
- `SessionController.kt`: optional param `termuxVaDaemonManager`; `updateState()` starts daemon on `Running` when `executionBackend==LD_FAST && driverMode==FREEDRENO_KGSL`, stops on `Stopped`/`Idle`/`Error`.
- `SessionCleanupCoordinator.kt`: trailing param `termuxVaDaemonManager`; `closeAllSessions()` calls `termuxVaDaemonManager?.stop()` before `purgeArtifacts`.
- `EnvironmentGenerator.kt`: "5c" block exports `TERMUX_VA_*`/`LIBVA_DRIVER_NAME` when `LD_FAST + FREEDRENO_KGSL`.
- `LdFastRunner.kt`: idempotent explicit export of same 4 vars after env generation.
- `MainActivity.kt`: field `termuxVaDaemonManager` constructed with `daemonBinaryPath = File(dirs.nativeLibDir, "lib_termux_va.so").absolutePath`, `socketDir = File(dirs.fakefsBaseDir, "tmp/termux-va")`; passed to `SessionController` and `DashboardViewModel` via `SessionCleanupCoordinator`.
- Tests: `TermuxVaDaemonManagerTest.kt` (4 tests), appended `EnvironmentGeneratorTest.kt`, `LdFastRunnerTest.kt`, `SessionCleanupCoordinatorTest.kt`, `SessionControllerTest.kt`. All green.

Module dependency direction: `app → {core:session, core:proot, bridge:wayland}`; `core:proot → core:session`; `bridge:wayland → core:session`. So `SessionCleanupCoordinator`/`SessionController` (in `core:session`) cannot import `core:proot` classes → `TermuxVaDaemonManager` placed in **`core:session`**.