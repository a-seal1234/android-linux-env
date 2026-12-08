# TASK-054 — Round 5: post-reinstall black screen — `MAX_MOUNTS` overflow + `/data` spelling leak in `reverse_translate_path` (2026-12-08, Xiaomi Pad 8 `d370854b`, USB)

**Reporter:** OpenCode / local Linux environment. **Mode:** user-reported regression diagnosis +
minimal native fix. Trigger: the round-4 APK reinstall (22:28:04) terminated the live session;
every subsequent session launch ended in a **black screen** because Hyprland aborted before
compositing. 2-attempt stop rule was not needed (root cause proven in one diagnostic pass).

## 1. Symptom

After the 22:28 reinstall, tapping **Launch GUI** produced a black session surface. `logcat`
(`ALW_Compositor`) showed, on both launch attempts (22:28:56, 22:29:05):

```
[ ERROR ] (main.cpp:134) | Config file '/tmp/android-session.lua' is invalid: not a regular file!
DEBUG from start-hyprland ]: Hyprland exited with code 1
```

The config file itself was present and sane (`files/fakefs/tmp/android-session.lua`, 0600, 4940 B),
and a full-session-env replay of the Hyprland `-c` check **passed** under `run-as` — so the failure
was specific to the live `untrusted_app` session process, not the file.

Hyprland 0.57.2's `-c` handling is `std::filesystem::canonical()` (→ `::realpath`) followed by
`is_regular_file()`. "not a regular file" therefore means **`realpath` succeeded but the `stat` of
the resolved path failed** — i.e. the path Hyprland ended up statting was wrong.

## 2. Diagnosis (instrumented `.so`, device-only)

A diagnostic `libvfs_preload.so` was built from the device sources with two targeted traces
(writes `<fakefs>/tmp/alw_t55_debug.log`; removed after diagnosis):

1. **one-shot mount-table dump** at `vfs_preload_init` (every `guest_prefix → host_prefix kind`);
2. **`realpath` / `fstatat` / `newfstatat` trace** gated on `strstr(path, "android-session")`.

The captured trace (pid 30035) was decisive:

```
realpath  in=/tmp/android-session.lua
          tpath=/data/user/0/com.alw.workstation/files/fakefs/tmp/android-session.lua
          res=/data/data/com.alw.workstation/files/fakefs/tmp/android-session.lua   ← symlink resolved
          out=/data/data/com.alw.workstation/files/fakefs/tmp/android-session.lua   ← LEAKED (not translated back)
fstatat   in=/data/data/com.alw.workstation/files/fakefs/tmp/android-session.lua
          tpath=<rootfs>/archlinux-default/data/data/com.alw.workstation/files/fakefs/tmp/android-session.lua
          rc=-1 errno=2 (ENOENT)
```

The mount-table dump showed the table **exactly full at 32 entries** (`mounts=32`), with the tail
passthrough entries (`/data`, `/system`, `/vendor`, `/apex`) **silently dropped** by the
`MAX_MOUNTS` bound.

## 3. Root cause — two overlapping bugs

| # | Bug | Mechanism |
|---|---|---|
| 1 | **`MAX_MOUNTS` overflow** (`vfs_internal.h`) | The table is bounded at 32. The LD_FAST overlay registers ~36 entries on this device (runtime sockets, FakeFS overlays, conditional synthetic `/proc` nodes, the round-4 `/proc/bus/pci` rewrite, `/dev/dri`, `/sys` overlays + the passthrough tail). Once full, the **last** entries — the `/data` / `/system` / `/vendor` / `/apex` `MOUNT_PASSTHROUGH` records — are dropped, so a host `/data/...` path no longer matches a passthrough and instead gets **rootfs-prefixed** by `translate_path` (ENOENT). |
| 2 | **`/data` spelling leak** (`vfs_core.c` `reverse_translate_path`) | The app exports `ALW_LD_FAST_*` with the `/data/user/0/...` spelling, but `/data/user/0` is a symlink to `/data/data`. glibc `realpath()` resolves it, so `reverse_translate_path` — which only prefix-matched the single exported spelling — failed to translate the resolved `/data/data/...` path back to a guest path and **leaked the host path into the guest as a "virtual" path**. |

Combined effect: Hyprland's canonicalized `-c` path came back as the leaked host path
`/data/data/.../android-session.lua`; with the `/data` passthrough dropped (bug 1), `translate_path`
rootfs-prefixed it → `stat` ENOENT → "not a regular file" → compositor exit 1 → black screen.

**Why the pre-reinstall (20:58) session survived:** the older `.so` registered fewer mounts (no
round-4 `/proc/bus/pci` entry), so the table did **not** overflow and the `/data` passthrough was
still present to absorb the bug-2 leak. The round-4 PCI mount is what pushed the table past 32 and
exposed the latent leak.

## 4. Fix (repo)

| File | Change |
|---|---|
| `core/proot/native/ld_fast/vfs_internal.h` | `MAX_MOUNTS` 32 → **64** (headroom over the ~36-entry overlay). |
| `core/proot/native/ld_fast/vfs_core.c` | New `alw_alt_app_spelling()` helper + cached `g_profile_root_alt` / `g_fakefs_root_alt`; `reverse_translate_path` now retries the **alternate app-tree spelling** (`/data/user/0` ↔ `/data/data`) after the primary prefix match, so a `realpath`-resolved path translates back to the guest path correctly. |

Comments in both files carry the `TASK-054` (round-5) attribution.

## 5. Verification

- **Syntax / gates:** `clang -fsyntax-only -Wall -Wextra` clean on both files (only pre-existing
  host-arch `#else`-branch noise); `./gradlew test assembleDebug` BUILD SUCCESSFUL (Kotlin gate
  unaffected — change is native-only).
- **In-guest rebuild (clean):** device source tree re-synced to repo state; `build_vfs.sh`
  `BUILD_OK` → `libvfs_preload.so` **152,696 B**, atomic install with backups
  (`.bak-t55-diag` 152,768 B = diagnostic build; `.bak-pre-t54-pci` 152,504 B = pre-round-4).
  Diagnostic traces + `alw_t55_debug.log` removed; `/data/local/tmp` staging files cleaned.
- **Session relaunch (fixed `.so`):** `Welcome to Hyprland!` at 22:47:47 (config check passes);
  full autostart chain alive (Hyprland, hyprpaper, quickshell `sekaipop` + `alw-fps`, dbus, dconf);
  bridge `ASurfaceControl direct scanout` at 3200×2136; **desktop renders** — Sekai Pop wallpaper,
  top bar (workspaces / 29 °C / clock / tray), dock, clock widget, guest FPS pill.
- **Clean-`.so` sanity:** `run_ldfast.sh /usr/bin/echo` → `ALW_CLEAN_SO_OK`.
- **Round-4 regression check:** gfxtest / vaapi chain unchanged (the fix only widens the mount
  table and adds a spelling retry; the `/proc/bus/pci` rewrite is untouched).

## 6. Related user-requested restore (same session): Firefox `user.js`

While the session was up, the user reported the Firefox config had "broken". Investigation found a
profile migration at ~22:50: the old profile `uob79bml.default-release` was moved to
`~/Old Firefox Data/` and a fresh profile `igkq2oxr.default-release-1796745024251` was made active
(`profiles.ini` / `installs.ini` rewritten). Browsing data (places.sqlite 5.2 MB, logins.db,
key4.db, cookies) was migrated into the new profile, but the **`user.js`** carrying the TASK-054
hardware-decode config was **not**. Restored (purely additive — the file was absent in the active
profile) by copying `Old Firefox Data/uob79bml.default-release/user.js` → active profile:

```
user_pref("media.hardware-video-decoding.force-enabled", true);
user_pref("media.ffmpeg.vaapi.enabled", true);
user_pref("widget.dmabuf.force-enabled", true);
user_pref("gfx.webrender.all", true);
user_pref("layers.acceleration.force-enabled", true);
user_pref("security.sandbox.gpu.level", 0);
```

This re-arms the force-enabled VAAPI/dmabuf/webrender prefs that TASK-054's HW-decode work depends
on. (The full old profile remains intact under `~/Old Firefox Data/` should a complete rollback be
desired.)

## 7. Known follow-up (observed, not yet fixed): first-frame / "tap-to-wake"

After a session launch the surface can remain black until the user **taps the screen once**, which
triggers a redraw and the desktop appears (user-confirmed: "just tapped the screen once, it updated
and came right up"). This is distinct from the round-5 compositor-abort black screen (Hyprland now
starts cleanly); it points at the presenter/bridge not scanout-ing the first frame(s) until an
input/damage event (or quickshell's QML scene still compiling). Candidate for a separate task.