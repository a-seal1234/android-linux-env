# TASK-041 / SUBTASK-4 — DNS + Browser Navigation (resolv.conf sync, `/dev/shm`, Chromium, Firefox)

**Owner:** worker (Bonsai 2.5) · **Harness:** local Linux + `adb -s d370854b`
**Prerequisites:** SUBTASK-1 (fresh preload with the `connect()`→real-nameserver DNS redirect
deployed; baseline probes P4/P5/P6/P10 recorded)
**Branch:** `main` (uncommitted TASK-041 WIP — preserve it)

## Goal

Browsers under the LD_FAST session must resolve and navigate: Chromium and Firefox load
`https://example.com`, guest DNS works even on networks that block public resolvers, and
`/dev/shm` is writable. Scope: the Kotlin-side DNS environment + browser wrappers only.

## What the WIP already covers (do not redo)

- `libvfs_preload.c` (deployed fresh by SUBTASK-1, **not yours to edit**): redirects
  `connect()` to `127.0.0.1:53`/`0.0.0.0:53` to the first real nameserver read from
  `<fakefs>/etc/resolv.conf`; glibc's stub resolver itself uses inlined `svc` syscalls that no
  `LD_PRELOAD` can trap — this connect-redirect is the glibc-resolver workaround.
- `RiceShimGenerator.kt` `alw-gui-run`: under `ALW_LD_FAST_ACTIVE=1` Chromium/Brave get
  `--enable-features=AsyncDns --dns-over-https-mode=off` (Chromium's own resolver reads
  resolv.conf via plain `open()`, which the preload translates). **Keep `AsyncDns` ENABLED.**
  The plan phrase "`--disable-features=AsyncDns`" would regress to the untrappable glibc
  resolver; only "DoH off" is the stable part. Do not flip the flag unless a probe proves the
  async client itself fails — and then report, do not silently regress.
- `FakeFsManager.kt` writes `files/fakefs/etc/resolv.conf` with **hardcoded**
  `nameserver 1.1.1.1\nnameserver 8.8.8.8` (line ~144) — this is the remaining gap.
- Firefox env: `installEnvShims` materializes `20-alw-nosandbox.sh`
  (`export MOZ_DISABLE_CONTENT_SANDBOX=1`, …) into `/etc/alw/env.d/`, which `alw-gui-run`
  sources for every guest app — verify it actually reaches Firefox under LD_FAST.

## Remaining work

1. **`/etc/resolv.conf` + `ConnectivityManager` sync:** extend `FakeFsManager` so the generated
   `resolv.conf` prefers the *active network's* DNS servers over the hardcoded public pair.
   Implementation: add an optional constructor parameter
   `dnsServersProvider: () -> List<String> = { emptyList() }` (keeps existing unit tests and the
   `ProotRunner`/`LdFastRunner` call sites untouched); write `nameserver` lines from the
   provider first, then fall back to `1.1.1.1`/`8.8.8.8`. Wire the provider in `MainActivity`
   from `ConnectivityManager` → `LinkProperties.dnsServers` of the active network.
2. **`/dev/shm` mapping:** verify (probe V3). The preload already maps `/dev/shm` →
   `files/fakefs/dev/shm` when `ALW_LD_FAST_FAKEFS` is set. If the probe fails, STOP and report
   — the fix would be preload-side (not yours).
3. **Chromium:** confirm navigation end-to-end (V4) and that the wrapper flags are present and
   correct (V5).
4. **Firefox:** confirm `MOZ_DISABLE_CONTENT_SANDBOX=1` reaches the Firefox process under
   LD_FAST (V6) and that it navigates without content-process crashes.

## Allowed Files

You may touch ONLY:

- `core/proot/src/main/java/com/alw/workstation/core/proot/fakefs/FakeFsManager.kt`
- `core/proot/src/test/java/com/alw/workstation/core/proot/fakefs/FakeFsManagerTest.kt`
- `core/proot/src/main/java/com/alw/workstation/core/proot/shim/RiceShimGenerator.kt` (browser wrapper/env changes only)
- `core/proot/src/test/java/com/alw/workstation/core/proot/shim/RiceShimGeneratorTest.kt`
- `app/src/main/java/com/alw/workstation/MainActivity.kt` (ONLY the `dnsServersProvider` wiring)
- `docs/tasks/TASK-041/evidence/subtask4-dns-browsers.md` (create; your evidence)

**Forbidden:** `libvfs_preload.c` (SUBTASK-3 owns it), all other `.kt`/`.cpp` files,
`LdFastRunner.kt` unless the provider wiring cannot avoid it (then STOP and report instead),
`TASKS.md`, `TASK-041/TASK.md`.

## On-Device Harness Rule (MANDATORY)

- EVERY device command: `adb -s d370854b shell run-as com.alw.workstation …`, optionally
  `sh files/run_ldfast.sh '<guest command>'` for guest execution.
- `files/run_ldfast.sh` execs the guest `/bin/bash` — ALWAYS pass a guest command; NEVER pass
  the host `/system/bin/sh` (or any bionic binary) as the guest command.
- NEVER extract the rootfs to `/data/local/tmp`; NEVER use the NDK to build guest artifacts.
- Single-file staging via `adb push /data/local/tmp/` + `run-as cp` into `files/fakefs/tmp/` is
  permitted.
- Deploy loop after any Kotlin change: `./gradlew :core:proot:test` → `./gradlew :app:assembleDebug`
  → `adb -s d370854b install -r app/build/outputs/apk/debug/app-debug.apk` → re-probe.

## Pass/Fail Verification

- **V1 — unit tests:** `./gradlew test` → BUILD SUCCESSFUL, 0 failures (all modules).
- **V2 — resolv.conf content:** with Wi-Fi active, start one LD_FAST session, then:
  ```bash
  adb -s d370854b shell run-as com.alw.workstation cat files/fakefs/etc/resolv.conf
  ```
  Expected: first `nameserver` line(s) = the network's DNS (from `LinkProperties`), fallback
  `1.1.1.1`/`8.8.8.8` still present. Unit test `FakeFsManagerTest` asserts provider ordering
  (provider first, no duplicates, fallback preserved when provider is empty).
- **V3 — `/dev/shm`:** `run-as sh files/run_ldfast.sh 'echo x > /dev/shm/t && cat /dev/shm/t && rm /dev/shm/t && echo SHM_OK'`
  → stdout `x` + `SHM_OK`, exit 0.
- **V4 — guest DNS via glibc resolver:** `run-as sh files/run_ldfast.sh 'getent hosts example.com; echo rc=$?'`
  → an IPv4 line + `rc=0`; and
  `run-as sh files/run_ldfast.sh 'curl -m 10 -sS -o /dev/null -w "%{http_code}" https://example.com; echo " rc=$?"'`
  → `200 rc=0`.
- **V5 — Chromium:** in the live session `hyprctl dispatch exec "chromium --enable-logging=stderr https://example.com"`
  → page renders; captured stderr contains none of `CANNOT LINK EXECUTABLE`, `proot error`,
  `ERR_NAME_NOT_RESOLVED`, `drmGetDevices2`; and
  `tr '\0' '\n' < /proc/$(pidof chrome)/environ | grep -E 'ALW_LD_FAST_ACTIVE|LD_LIBRARY_PATH'`
  shows the LD_FAST env is inherited. (Read `/proc` from a kitty in-session or via `run-as`.)
- **V6 — Firefox:** in the live session `hyprctl dispatch exec firefox https://example.com` →
  page renders; `tr '\0' '\n' < /proc/$(pidof firefox)/environ | grep MOZ_DISABLE_CONTENT_SANDBOX`
  → `MOZ_DISABLE_CONTENT_SANDBOX=1`; stderr shows no content-process sandbox crash loop
  (`Sandbox: …` fatal lines). If the env var is missing, fix it inside the allowed shim files
  (attempt 1), re-verify (attempt 2).

## Stop Rule

Maximum **2 fix attempts** per item (V2/V4/V5/V6 each). If any verification still fails after
its 2 attempts — especially anything that would require editing `libvfs_preload.c` — STOP
immediately and report the raw stderr/errno, the failing command, and the file you were
forbidden to touch that owns the fix.

## Hand-off

Write `docs/tasks/TASK-041/evidence/subtask4-dns-browsers.md`: gradle result, resolv.conf
diff (before/after), V2–V6 raw outputs, browser screenshots, and the final blocker-by-blocker
verdict table for TASK-041.
