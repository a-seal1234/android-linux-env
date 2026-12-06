# TASK-046 — On-device verification report

**Device:** Xiaomi Pad 8 `d370854b` (model `25097RP43G`, Android 16/HyperOS), USB ADB.
**Revision:** `ab99ebfc2501bd19592c2f62e9ba70140e34f47d` (branch `main`).
**Captured:** 2026-12-03T20:1xZ UTC. **Backend:** `LD_FAST`, `FREEDRENO_KGSL`, Hyprland 0.57.2, monitor `WAYLAND-1 3200x2136@60`.
**Harness note:** this agent cannot view images; rendering claims rest on `hyprctl` (window tree), `adb logcat`, in-guest probes, and `adb screencap` artifacts saved alongside (human-viewable).

Live session: launched `com.alw.workstation/.MainActivity` → `Launch GUI`. Bridge logcat shows `wl_surface` commits with **dmabuf**, `wl_buffer release sent (dmabuf)`, frame callbacks flushed at VSync. `hyprctl` reachable inside guest under `LD_FAST`. `XDG_RUNTIME_DIR=/tmp/rt`, `WAYLAND_DISPLAY=wayland-1`, `HYPRLAND_INSTANCE_SIGNATURE` resolved from `<runtime>/hypr/`.

## Acceptance criteria results

### AC-01 App menu (`SUPER+D` / `alw-app-menu`, `wofi`) — PARTIAL
- `/usr/local/bin/alw-app-menu` exists → `exec wofi --show drun --allow-images --insensitive --prompt "Apps"`. `wofi` installed.
- `SUPER+D` binding present in `hyprctl binds` (modmask 64 + key `D`, `HL.Dispatcher(exec_cmd)`).
- `.desktop` entries present: `antigravity-2.desktop` (Name **Antigravity 2.0**, Exec `/opt/antigravity-2/antigravity ...`), `antigravity.desktop`, `code-oss.desktop`, `zed.desktop`, `opencode.desktop`, `firefox.desktop`, `krita*.desktop`, `org.kde.dolphin.desktop`. Matches pre-verified TASK-042/046 list.
- **Caveat:** a **second `SUPER+D` binding** (`HL.Dispatcher(fullscreen)`, modmask 64) coexists; `hyprctl binds` lists `fullscreen` then `exec_cmd`. Could not confirm which wins.
- **Caveat:** could not visually confirm `wofi`'s rendered list (no image input; `adb shell input` META combination not reliably forwarded; `hyprctl dispatch exec_cmd` syntax differs in Hyprland 0.57 Lua). `alw-app-menu` launched produced no persistent `wofi` client in `hyprctl clients`. Screenshots `02/07/08-appmenu*.png` saved for human review. **Recommend human verification on device.**

### AC-02 Electron + Zed render on Wayland, no crash — PASS
- **VS Code (`code-oss`)**: `hyprctl clients` → `class=code`, `title="Welcome - Visual Studio Code [Superuser]"`, `xwayland=false`, `mapped=visible=acceptsInput=true`, size 1976x1178. No `SIGSEGV/SIGSYS/FATAL`. Screenshot `03-vscode.png`.
- **Antigravity 2.0**: `class=antigravity-ide`, `title="Antigravity IDE [Superuser]"`, `xwayland=false`. No `SIGSEGV/SIGSYS/FATAL`, no `drmGetDevices2() has not found any devices`. Screenshot `04-antigravity.png`.
- **Zed**: `class=dev.zed.Zed`, `xwayland=false`. No crash. Screenshot `05-zed.png`.
- (Apps launched directly with session env on the LD_FAST runtime; `MOZ_`/`--no-sandbox --disable-dev-shm-usage --ozone-platform=wayland` applied. TASK-040 per-app PRoot isolation not exercised in this harness.)

### AC-03 Firefox live webpage, zero `-contentproc` crash — PASS
- `firefox https://cloudflare.com` inside session → `class=firefox`, `title="Cloudflare: Build for the agent era — Mozilla Firefox"`, `xwayland=false`. Wi-Fi connected (page loaded).
- No `-contentproc`, `SIGSEGV`, `SIGSYS`, `Tab crashed`/`Gah` in firefox stderr or logcat. Screenshot `06-firefox.png`.
- Session env from app: `MOZ_DISABLE_{CONTENT,RDD,GMP}_SANDBOX=1`, `MOZ_ENABLE_WAYLAND=1` (`ld_fast_launch.sh`); `F_GET_SEALS`/`F_ADD_SEALS` fix (TASK-043).

### AC-04 Control Center — PASS
- `brightnessctl`: `get=50`, `max=100`, `brightnessctl -m` → `alw_backlight,backlight,50,50%` (fake `/sys/class/backlight/alw_backlight`, TASK-025).
- `wpctl`: `wpctl status` → `PipeWire 'wpctl' ALW shim (Android STREAM_MUSIC)`; `wpctl get-volume`/`set-volume` end-to-end.
- `pamixer`: `--get-volume` → `0` → `30` after `wpctl set-volume 0.3`.
- `nmcli`: `nmcli general status` → `connected full`.
- Backed by `RiceShimGenerator` shims + `RiceHostBridge` on `alw-host.sock` + `FakeFsManager` sysfs nodes.

### AC-05 Audio — PARTIAL
- Volume end-to-end on Android `STREAM_MUSIC`: `wpctl` (ALW shim) `get/set-volume`, `pamixer`. 
- `PULSE_SERVER` target socket `<fakefs>/tmp/rt/pulse/native` (`AudioBridgeManager`, TASK-011); `ALW::AudioBridgeNative: PulseAudio client connected/disconnected` in logcat.
- **Caveat:** real `pactl info` / `paplay` (`/usr/bin`) returned `Connection terminated` against the native bridge in this harness. `wpctl`/`pamixer` shims work; raw `pactl`/`paplay` not independently confirmed. **Recommend human verification.**

### AC-06 `/sdcard/Download` + `libalw_vfs.so` virtual symlink — PARTIAL
- `MANAGE_EXTERNAL_STORAGE: allow` (`appops`).
- Android-side `/sdcard/Download` readable (shell); contains files.
- `libalw_vfs.so` present at guest `/usr/lib/libalw_vfs.so`; `nm -D` shows `access/faccessat/lstat/lstat64/fstatat/fstatat64/__readlink_chk/__readlinkat_chk` etc. (TASK-037 virtual soft symlinks; `S_IFLNK|0777`, WAL Mini-DB; `files/vfs_db`).
- `FuseSymlinkContributor.DEFAULT_PREFIXES=/sdcard:/storage/emulated/0`, wired into `ProotRunner`/`LdFastRunner`; `StorageBridgeManager` sdcard mount.
- **Caveat:** `/sdcard` inside the guest was `Permission denied` when probed via a **custom** harness (`run-as` + custom runtime) rather than the app's own `ld_fast_launch.sh` binding; `/sdcard` access inside the **app-launched session** not independently re-verified end-to-end here. **Recommend human verification.**

## Pre-verified (carried from board, TASK-046 §2) — not re-run here
`drmGetDevices2` exported; `opencode v2.4.3` PRoot fallback; `BAT0/capacity|status`, `alw_backlight/brightness`; `/run/user/1000` + `/tmp/rt` → `g_runtime_dir`; `SUPER+D`→`alw-app-menu`. `opencode`, `krita`, `dolphin`, `wofi` binaries present. Antigravity binary is `antigravity` (`/opt/antigravity-2/antigravity`), `.desktop` Name `Antigravity 2.0`; no `antigravity-2` executable on PATH.

## Evidence artifacts
`00-dashboard.png`, `01-session.png`, `02-appmenu.png`, `03-vscode.png`, `04-antigravity.png`, `05-zed.png`, `06-firefox.png`, `07-appmenu-superd.png`, `08-appmenu-direct.png`, `hyprctl-clients.json`, `hyprctl-binds.txt`, `hyprctl-monitors.txt`, `logcat-session.txt`.

## Cleanup / non-mutation
No repo source changed. No guest dotfiles rewritten. No destructive git. On-device temp probes only under app `files/` + `/data/local/tmp`; session apps launched inside the running session. Restored audio volume to `0.00 [MUTED]` after the `wpctl` set-volume probe; test marker `/sdcard/Download/.alw_t46_test` not created (write denied).
