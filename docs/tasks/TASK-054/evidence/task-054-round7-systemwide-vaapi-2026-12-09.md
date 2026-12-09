# TASK-054 Round 7 — System-wide & Upgrade-safe Firefox VA-API Productization (2026-12-09)

**Owner / harness:** OpenCode / local Linux environment + `adb` wireless (`100.78.140.111:34515`, Xiaomi Pad 8 `25097RP43G` / yupei, Android 16).
**Branch:** `main`. **Gate:** `./gradlew test assembleDebug` → **BUILD SUCCESSFUL** (final run; 2-attempt rule honored — attempt 1 failed on a Kotlin nested-block-comment bug introduced by this round's KDoc, fixed before attempt 2).

## 1. User-verified on-device result (the fix set being productized)

Verified on the Xiaomi Pad 8 (2026-12-09, user-performed GUI check) with the fix set below:

- `about:support` **Hardware Decoding: Supported** — H264, VP9, AV1, HEVC
- `about:support` **Hardware Encoding: Supported** — H264, VP9, HEVC
- (VP8 remains unsupported — termux-va daemon limitation recorded since round 4, not a regression.)

**Fix set (device-side, manual at verification time):**

1. **gfxtest glx-probe patch** — Firefox's bundled `gfxtest glx` reports
   `MESA_ACCELERATED=FALSE` and omits `DRM_RENDERDEVICE` on the KGSL-only Adreno
   environment, which makes gfxInfo blocklist hardware video decoding. A wrapper
   over `/usr/lib/firefox/gfxtest` (pristine ELF kept as `gfxtest.real`) patches the
   probe report: `MESA_ACCELERATED`/`FALSE` → `.../TRUE` + appends
   `DRM_RENDERDEVICE`/`/dev/kgsl-3d0` when absent, preserving the `-f <fd>` output
   descriptor contract and the pristine exit code.
2. **Six force-enabled VA-API / WebRender prefs** — applied at the time through the
   profile `user.js`: `media.hardware-video-decoding.force-enabled`,
   `media.ffmpeg.vaapi.enabled`, `widget.dmabuf.force-enabled`, `gfx.webrender.all`,
   `layers.acceleration.force-enabled`, `security.sandbox.gpu.level=0`.

Round 7 makes both halves **system-wide & upgrade-safe** in the repo (pacman-hooked +
AutoConfig-based, instead of profile-local/manual).

## 2. Read-only device probe facts (pre-deploy, `run-as com.alw.workstation`)

| Probe | Result |
|---|---|
| `usr/lib/firefox/gfxtest` | 669 B shell wrapper created 2026-12-09 08:51 (user's manual verification artifact); header `23 21 2f 75` (`#!/u`) — **not ELF** |
| `usr/lib/firefox/gfxtest.real` | 42,616 B pristine ELF (2026-12-02) |
| Profile `user.js` (`~/.config/mozilla/firefox/igkq2oxr.default-release-1796745024251/user.js`) | all 6 force-enabled prefs present (`user_pref`) |
| `usr/local/bin/alw-wrap-firefox-gfxtest`, `etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook`, `usr/lib/firefox/defaults/pref/alw-autoconfig.js`, `usr/lib/firefox/alw-vaapi.cfg` | **absent** before this round (only `99-alw-fix-dt-needed.hook` + `channel-prefs.js` present) |

## 3. Repo productization (code)

Placement follows the existing patterns found read-only first: pacman PostTransaction
hook materialization mirrors `ArchProvisioningScriptBuilder` step 2 (`99-alw-fix-dt-needed.hook`
heredoc block, written before the first pacman transaction + guarded one-shot pass at the
end); wrapper/shim constants mirror `RiceShimGenerator` house style.

- **`RiceShimGenerator.kt`** — new constants `ALW_GFXTEST_WRAPPER` (the device-verified
  patch logic, `#!/usr/bin/bash`), `ALW_WRAP_FIREFOX_GFXTEST` (idempotent installer:
  Firefox absent → exit 0; gfxtest non-ELF (already wrapped) → exit 0; pristine ELF →
  `mv gfxtest gfxtest.real` + write wrapper + `chmod 0755`), `ALW_FIREFOX_GFXTEST_HOOK`
  (`Type = Package` / `Target = firefox` / `Operation = Install|Upgrade` /
  `When = PostTransaction` / `Exec = /usr/local/bin/alw-wrap-firefox-gfxtest`),
  `ALW_FIREFOX_AUTOCONFIG_JS` (`general.config.filename=alw-vaapi.cfg`,
  `general.config.obscure_value=0`) and `ALW_FIREFOX_VAAPI_CFG` (first line
  `// ALW system-wide VA-API defaults` + the 6 `defaultPref`s — user prefs keep
  precedence, non-destructive to per-profile `user.js`). New
  `installFirefoxVaApiSystemFixes(rootfsDir)` writes all four artifacts and applies the
  wrap immediately (host-side mirror `applyGfxtestWrapIfPristineElf`: ELF-magic check →
  rename → wrapper write; idempotent, never touches a non-ELF gfxtest).
- **Session-ensure wiring** — `LdFastRunner.buildLaunchCommand` + `ProotRunner.buildLaunchCommand`
  call `installFirefoxVaApiSystemFixes(rootfsDir)` beside `installShims`/`installEnvShims`
  (runs on every session start).
- **`ArchProvisioningScriptBuilder.kt`** — step 2 materializes the helper + hook +
  autoconfig js + vaapi cfg via heredocs **before the first pacman transaction** (so the
  hook fires for every Firefox install/upgrade); a guarded one-shot
  `alw-wrap-firefox-gfxtest` pass runs at the end (no-op when Firefox is absent).

## 4. Local verification (host, before commit)

- `bash -n` clean on the generated provisioning script, the helper, and the wrapper.
- Helper embedded in the provisioning script is **byte-identical** to the
  session-ensure artifact (`trimEnd().lines()` heredoc pattern, matching the
  `fix-dt-needed` house style).
- Functional simulation (path-rewritten copies, fake `gfxtest.real`): **23/23 PASS** —
  helper idempotency (ELF → wrap; re-run no-op; absent-Firefox no-op; foreign script
  untouched), wrapper non-glx passthrough with rc preservation, glx patching
  (FALSE→TRUE, DRM append, key order), `-f <fd>` delivery (fd gets the patched report,
  stdout silent), existing `DRM_RENDERDEVICE` not duplicated, already-TRUE untouched,
  trailing bare `-f` cannot hang the shift loop.

## 5. Gates (unit tests)

`./gradlew test assembleDebug` → **BUILD SUCCESSFUL**; recently-run suites: **370 tests,
0 failures, 0 errors**. New tests this round:

| Test | Class | Count |
|---|---|---|
| wrapper/helper/hook/autoconfig content + install materialization + immediate-wrap idempotency + foreign-script guard | `RiceShimGeneratorTest` | +7 (30 total) |
| `testFirefoxVaApiSystemFixWired` (targets, hook fields, pref payload, pre-transaction ordering, one-shot pass) | `ArchProvisioningScriptBuilderTest` | +1 (6 total) |
| `firefoxVaApiSystemFixMaterializedAtSessionEnsure` | `LdFastRunnerTest` | +1 (7 total) |
| `testFirefoxVaApiSystemFixMaterializedAtSessionEnsure` | `ProotRunnerTest` | +1 (11 total) |

Attempt 1 failure (fixed, counted toward the 2-attempt rule): Kotlin block comments
**nest** — the literal `pref/*.js` inside a KDoc opened a nested comment and broke the
file parse (`Unclosed comment` at EOF). Reworded the KDoc; no `/*` sequence remains in
any comment added this round.

## 6. On-device deployment (non-destructive, no APK reinstall)

Staged the four repo-generated artifacts into the guest rootfs via
`run-as com.alw.workstation` (round-4 deployment pattern; live session untouched):

| Artifact | Device result |
|---|---|
| `usr/local/bin/alw-wrap-firefox-gfxtest` | 1,854 B, `0755`, readback **byte-identical** |
| `etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook` | 238 B, `0644`, readback **byte-identical** |
| `usr/lib/firefox/defaults/pref/alw-autoconfig.js` | 512 B, `0644`, readback **byte-identical** |
| `usr/lib/firefox/alw-vaapi.cfg` | 342 B, `0644`, readback **byte-identical** |

- The user's manually verified wrapper (669 B, 08:51) and `gfxtest.real` were **not
  touched**; the deployed helper is a deterministic no-op against the current device
  state (`gfxtest` header `23 21 2f 75` = non-ELF → helper exits 0 without writing —
  branch covered by the host simulation).
- **Upgrade-safety chain:** future `pacman -S/upgrade firefox` restores the pristine ELF
  `gfxtest` → PostTransaction hook fires → helper re-moves it to `gfxtest.real` and
  reinstalls the wrapper. AutoConfig files are ALW-owned (outside the pacman firefox
  payload) and are re-materialized idempotently at every session start.
- In-guest helper execution was not forced this round (no session disruption); the hook
  runs it naturally at the next Firefox transaction, and the logic is simulation-verified
  against the exact device-state bytes.

## 7. Pending / out of scope this round

- APK reinstall not requested for round 7 — the repo artifacts ship through
  `installFirefoxVaApiSystemFixes` at the next session start on any build containing this
  commit (device already carries them via staging).
- `about:support` GUI re-check after a repo-build reinstall remains the user-performed
  flow (AC-04); expectation unchanged — the productized fix set is logic-identical to
  the user-verified device state.