package com.alw.workstation.core.proot.shim

import java.io.File

/**
 * Generates PRoot compatibility shims in /usr/local/bin (preceding /usr/bin in PATH).
 * Ensures third-party Arch Linux / Hyprland rice installers (such as end-4/dots-hyprland,
 * sekaipop, ML4W) run smoothly without failing on systemd, SysV IPC, architecture checks, or PAM.
 */
object RiceShimGenerator {

    const val PLASMA_SESSION_START_SHIM = """#!/bin/bash
# KDE Plasma Session Starter for Nested KWin Wayland
echo "Starting plasma session at ${'$'}(date)"
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:${'$'}PATH
export XDG_RUNTIME_DIR="${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}"
export WAYLAND_DISPLAY=wayland-1
export XDG_CURRENT_DESKTOP=KDE
export DESKTOP_SESSION=plasma
export QT_QPA_PLATFORM=wayland
export GDK_BACKEND=wayland
export MESA_LOADER_DRIVER_OVERRIDE="${'$'}{MESA_LOADER_DRIVER_OVERRIDE:-zink}"
export GALLIUM_DRIVER="${'$'}{GALLIUM_DRIVER:-zink}"

for i in ${'$'}(seq 1 50); do
    if [ -S "${'$'}XDG_RUNTIME_DIR/wayland-1" ]; then
        break
    fi
    sleep 0.1
done

plasmashell &
echo "plasmashell started pid=${'$'}!"
konsole --nofork --hold -e /bin/bash -c "fastfetch; glxinfo -B 2>&1 | head -n 20; exec bash" &
echo "konsole started pid=${'$'}!"
wait
"""

    const val STARTPLASMA_WAYLAND_SHIM = """#!/bin/bash
# PRoot Compatibility Shim for startplasma-wayland
echo "=== startplasma-wayland started at ${'$'}(date) ==="
export PATH=/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:${'$'}PATH
export XDG_RUNTIME_DIR="${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}"
mkdir -p "${'$'}XDG_RUNTIME_DIR"
chmod 0700 "${'$'}XDG_RUNTIME_DIR" 2>/dev/null || true
HOST_WAYLAND="${'$'}{WAYLAND_DISPLAY:-wayland-0}"
export WAYLAND_DISPLAY="${'$'}HOST_WAYLAND"
echo "XDG_RUNTIME_DIR=${'$'}XDG_RUNTIME_DIR, WAYLAND_DISPLAY=${'$'}WAYLAND_DISPLAY"
ls -la "${'$'}XDG_RUNTIME_DIR" || true

WRAPPER=""
if [ -z "${'$'}DBUS_SESSION_BUS_ADDRESS" ]; then
    WRAPPER="dbus-run-session"
fi

# Nested KWin on the Android Wayland bridge: the KWin Wayland platform requires
# OpenGL compositing (QPainter is unsupported -> "quitting KWin as it is broken").
# The bridge exposes wl_shm only (no zwp_linux_dmabuf_v1), so force Mesa's software
# wl_shm EGL path (llvmpipe). Zink would require dmabuf WSI and crash.
export LIBGL_ALWAYS_SOFTWARE=1
export MESA_LOADER_DRIVER_OVERRIDE=llvmpipe
export GALLIUM_DRIVER=llvmpipe
export WLR_RENDERER=pixman
export QT_QUICK_BACKEND=software
# Capture KWin's exact crash point in guest stderr
export QT_LOGGING_RULES="kwin_*.debug=true;qt.qpa.wayland*.debug=true"

exec ${'$'}WRAPPER kwin_wayland --wayland-display "${'$'}HOST_WAYLAND" --socket wayland-1 --width 3200 --height 2136 --scale 1.75 --no-lockscreen --no-global-shortcuts --exit-with-session /usr/local/bin/plasma-session-start
"""

    const val SYSTEMCTL_SHIM = """#!/bin/bash
# PRoot Rice Compatibility Shim for systemctl
set -e

GUI_DAEMONS="waybar swaync mako swww-daemon pipewire wireplumber ags plasma-plasmashell plasma-xdg-desktop-portal-kde"
HARDWARE_DAEMONS="NetworkManager bluetooth ufw powerdevil upower udisks2"

is_gui_daemon() {
    local target="${'$'}1"
    target="${'$'}{target%.service}"
    for d in ${'$'}GUI_DAEMONS; do
        if [ "${'$'}d" = "${'$'}target" ]; then
            return 0
        fi
    done
    return 1
}

is_hardware_daemon() {
    local target="${'$'}1"
    target="${'$'}{target%.service}"
    for d in ${'$'}HARDWARE_DAEMONS; do
        if [ "${'$'}d" = "${'$'}target" ]; then
            return 0
        fi
    done
    return 1
}

register_hyprland_autostart() {
    local daemon="${'$'}1"
    local target_home="${'$'}{HOME:-/home/alw}"
    if [ -z "${'$'}target_home" ] || [[ "${'$'}target_home" == /data/* ]]; then
        if [ -d "/home/alw" ]; then
            target_home="/home/alw"
        else
            target_home="/root"
        fi
    fi
    local config_dir="${'$'}target_home/.config/hypr"
    local autostart_conf="${'$'}config_dir/autostart.conf"
    mkdir -p "${'$'}config_dir"
    touch "${'$'}autostart_conf"
    if ! grep -q "exec-once.*=.*${'$'}daemon" "${'$'}autostart_conf"; then
        echo "exec-once = ${'$'}daemon" >> "${'$'}autostart_conf"
    fi
    if [ -n "${'$'}WAYLAND_DISPLAY" ]; then
        if ! pgrep -x "${'$'}daemon" >/dev/null 2>&1; then
            nohup "${'$'}daemon" >/dev/null 2>&1 &
        fi
    fi
}

case "${'$'}{1:-}" in
    poweroff|reboot|suspend|hibernate|hybrid-sleep|suspend-then-hibernate|kexec|soft-reboot)
        echo "ALW: '${'$'}1' is handled by the Android host (no systemd in PRoot)."
        exit 0
        ;;
    is-system-running)
        echo "running"
        exit 0
        ;;
esac

is_user=0
action=""
units=()

while [ ${'$'}# -gt 0 ]; do
    case "${'$'}1" in
        --user)
            is_user=1
            shift
            ;;
        start|enable|restart|status|is-active|is-enabled)
            action="${'$'}1"
            shift
            ;;
        --now)
            shift
            ;;
        daemon-reload)
            exit 0
            ;;
        -*)
            shift
            ;;
        *)
            units+=("${'$'}1")
            shift
            ;;
    esac
done

for unit in "${'$'}{units[@]}"; do
    base_unit="${'$'}{unit%.service}"
    if is_hardware_daemon "${'$'}base_unit"; then
        exit 0
    fi
    if [ "${'$'}is_user" -eq 1 ] && is_gui_daemon "${'$'}base_unit"; then
        case "${'$'}action" in
            enable|start|restart)
                register_hyprland_autostart "${'$'}base_unit"
                ;;
            is-active|is-enabled|status)
                exit 0
                ;;
        esac
    fi
done

exit 0
"""

    const val SERVICE_SHIM = """#!/bin/bash
# PRoot Compatibility Shim for service
exec /usr/local/bin/systemctl "${'$'}@"
"""

    const val LOGINCTL_SHIM = """#!/bin/bash
# PRoot Compatibility Shim for loginctl (TASK-025)
case "${'$'}{1:-}" in
    list-sessions)
        echo "1 1000 alw seat0 tty1"
        ;;
    show-session|session-status)
        echo "Id=1"
        echo "User=1000"
        echo "Name=alw"
        echo "Type=wayland"
        echo "Class=user"
        echo "Active=yes"
        echo "State=active"
        ;;
    terminate-session|lock-session|unlock-session|activate|poweroff|reboot|suspend|hibernate|kill-session)
        echo "ALW: '${'$'}1' is managed by the Android host (no systemd-logind in PRoot)."
        ;;
    *)
        echo "Active=yes"
        echo "State=active"
        echo "Type=wayland"
        ;;
esac
exit 0
"""

    const val EXIT_ZERO_STUB = """#!/bin/bash
# Fast exit-0 stub for missing hardware daemon
exit 0
"""

    const val PKEXEC_SHIM = """#!/bin/bash
# PRoot Compatibility Shim for pkexec
while [ ${'$'}# -gt 0 ]; do
    case "${'$'}1" in
        --user|--disable-internal-agent)
            shift 2
            ;;
        -*)
            shift 1
            ;;
        *)
            break
            ;;
    esac
done

if [ ${'$'}# -eq 0 ]; then
    exit 0
fi

# Guest applications render on the Adreno 825 through Turnip + Zink (Kopper).
# The compositor itself stays on kms_swrast (GBM EGL init fails with zink on the
# PRoot virtual DRM node), so the accelerated path is applied per application.
export VK_ICD_FILENAMES="${'$'}{VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}"
export VK_DRIVER_FILES="${'$'}{VK_DRIVER_FILES:-${'$'}VK_ICD_FILENAMES}"
export MESA_LOADER_DRIVER_OVERRIDE=zink
export GALLIUM_DRIVER=zink
export LIBGL_ALWAYS_SOFTWARE=0
export TU_DEBUG="${'$'}{TU_DEBUG:-noconform,noubwc}"
export MESA_VK_WSI_PRESENT_MODE="${'$'}{MESA_VK_WSI_PRESENT_MODE:-immediate}"
export MESA_GL_VERSION_OVERRIDE="${'$'}{MESA_GL_VERSION_OVERRIDE:-4.6}"

exec "${'$'}@"
"""

    const val XDG_OPEN_SHIM = """#!/bin/bash
# PRoot Compatibility Shim for xdg-open (TASK-025: host bridge first)
TARGET="${'$'}1"
if [ -z "${'$'}TARGET" ]; then
    exit 0
fi

if [ -S "${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}/alw-host.sock" ]; then
    RESP="$(alw-host-query "open ${'$'}TARGET" 2>/dev/null)"
    case "${'$'}RESP" in
        ok=1*) exit 0 ;;
    esac
fi

if command -v am >/dev/null 2>&1; then
    am start -a android.intent.action.VIEW -d "${'$'}TARGET" >/dev/null 2>&1 || true
elif [ -x /system/bin/am ]; then
    /system/bin/am start -a android.intent.action.VIEW -d "${'$'}TARGET" >/dev/null 2>&1 || true
fi
exit 0
"""

    const val RENDERER_ENV_SHIM = """#!/bin/sh
# 10-alw-renderer.sh: Adreno GPU and Turnip/Vulkan/Zink/freedreno/ANGLE renderer configuration.
# Guest applications render on the Adreno 825 through Turnip (Vulkan).
# The compositor itself stays on kms_swrast (GBM EGL init fails with zink on the
# PRoot virtual DRM node), so the accelerated path is applied per application.
export VK_ICD_FILENAMES="${'$'}{VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}"
export VK_DRIVER_FILES="${'$'}{VK_DRIVER_FILES:-${'$'}VK_ICD_FILENAMES}"
export LIBGL_ALWAYS_SOFTWARE=0
export TU_DEBUG="${'$'}{TU_DEBUG:-noconform,noubwc}"
export MESA_VK_WSI_PRESENT_MODE="${'$'}{MESA_VK_WSI_PRESENT_MODE:-immediate}"
export MESA_GL_VERSION_OVERRIDE="${'$'}{MESA_GL_VERSION_OVERRIDE:-4.6}"
# TASK-035: Quickshell (Qt6 QML) must finish FBO rendering synchronously before
# commit — the threaded render loop + Explicit Sync fences artifact on Turnip/Zink.
export QSG_RENDER_LOOP="${'$'}{QSG_RENDER_LOOP:-basic}"

# TASK-038: GLES backend selector. Google ANGLE's Vulkan backend is the default
# when the guest bundle is installed (/opt/angle/lib); Mesa Zink stays the instant
# fallback and the default when the bundle is absent.
#   ALW_GL_BACKEND=angle     -> ANGLE (Vulkan/Turnip)
#   ALW_GL_BACKEND=freedreno -> Mesa freedreno Gallium on /dev/kgsl-3d0 (no Vulkan)
#   ALW_GL_BACKEND=zink      -> Mesa Zink over Turnip Vulkan
if [ -z "${'$'}ALW_GL_BACKEND" ]; then
    if [ -d /opt/angle/lib ]; then ALW_GL_BACKEND=angle; else ALW_GL_BACKEND=freedreno; fi
fi
export ALW_GL_BACKEND
case "${'$'}ALW_GL_BACKEND" in
    freedreno)
        # Renders GL/GLES straight on the Adreno: the guest Mesa ships kgsl_dri.so and
        # eglinfo reports "EGL driver name: kgsl", renderer "Adreno (TM) 825", ES 3.2 and
        # GL 4.6 core. Assigned unconditionally so an inherited zink override cannot win.
        export MESA_LOADER_DRIVER_OVERRIDE=kgsl
        export GALLIUM_DRIVER=kgsl
        export LIBGL_ALWAYS_SOFTWARE=0
        # TASK-035: the host presents committed dma-bufs with a linear mmap upload,
        # so freedreno must not render tiled/UBWC or the frame shears into macro
        # tiles. sysmem+noubwc keeps every guest surface linear.
        export FD_MESA_DEBUG="${'$'}{FD_MESA_DEBUG:-sysmem,noubwc}"
        ;;
    angle)
        if [ -d /opt/angle/lib ]; then
            LD_LIBRARY_PATH="/opt/angle/lib${'$'}{LD_LIBRARY_PATH:+:${'$'}LD_LIBRARY_PATH}"
            export LD_LIBRARY_PATH
            export ANGLE_DEFAULT_PLATFORM=vulkan
            unset MESA_LOADER_DRIVER_OVERRIDE GALLIUM_DRIVER
        else
            # Bundle missing: never leave a process without a GLES implementation.
            ALW_GL_BACKEND=zink
            export ALW_GL_BACKEND
        fi
        ;;
esac
if [ "${'$'}ALW_GL_BACKEND" = "zink" ]; then
    if [ -d /opt/drivers/turnip/active ] || grep -qa "kgsl-3d0" /usr/lib/libvulkan_freedreno.so 2>/dev/null || [ "${'$'}{ALW_FORCE_ZINK:-0}" = "1" ]; then
        export MESA_LOADER_DRIVER_OVERRIDE=zink
        export GALLIUM_DRIVER=zink
    else
        export LIBGL_ALWAYS_SOFTWARE=1
        export MESA_LOADER_DRIVER_OVERRIDE=llvmpipe
        export GALLIUM_DRIVER=llvmpipe
    fi
fi
"""

    const val NOSANDBOX_ENV_SHIM = """#!/bin/sh
# 20-alw-nosandbox.sh: disable sandboxing for guest desktop applications under PRoot (TASK-036)
export MOZ_DISABLE_CONTENT_SANDBOX=1
export MOZ_DISABLE_RDD_SANDBOX=1
export MOZ_DISABLE_GMP_SANDBOX=1
export MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1
export QTWEBENGINE_DISABLE_SANDBOX=1
export ELECTRON_OZONE_PLATFORM_HINT=wayland

# Ensure /dev/shm is writable
if [ ! -w /dev/shm ] 2>/dev/null; then
    mkdir -p /dev/shm 2>/dev/null || true
    chmod 1777 /dev/shm 2>/dev/null || true
fi

# Start session D-Bus if not present
if [ -z "${'$'}DBUS_SESSION_BUS_ADDRESS" ]; then
    if [ -S /tmp/rt/bus ]; then
        export DBUS_SESSION_BUS_ADDRESS="unix:path=/tmp/rt/bus"
    elif [ -S /run/user/1000/bus ]; then
        export DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/1000/bus"
    elif command -v dbus-launch >/dev/null 2>&1; then
        eval "${'$'}(dbus-launch --sh-syntax --exit-with-session 2>/dev/null)"
    fi
fi

# Build/inject libnosandbox.so via LD_PRELOAD intercepting prctl(PR_SET_SECCOMP) and namespace flags in unshare()
if [ ! -f /usr/lib/libnosandbox.so ] && [ -f /etc/alw/libnosandbox.c ] && command -v gcc >/dev/null 2>&1; then
    gcc -shared -fPIC /etc/alw/libnosandbox.c -o /usr/lib/libnosandbox.so -ldl 2>/dev/null || true
fi
if [ -f /usr/lib/libnosandbox.so ]; then
    case ":${'$'}LD_PRELOAD:" in
        *:/usr/lib/libnosandbox.so:*) ;;
        *) export LD_PRELOAD="/usr/lib/libnosandbox.so${'$'}{LD_PRELOAD:+:${'$'}LD_PRELOAD}" ;;
    esac
fi
"""

    const val RUNTIME_ENV_SHIM = """#!/bin/sh
# 30-alw-runtime.sh: runtime memory tuning and CPU core pinning (TASK-036)
export MALLOC_ARENA_MAX=2

# Pin process to performance cores CPUs 3-7 (mask 0xf8 = 0b11111000)
if command -v taskset >/dev/null 2>&1; then
    taskset -p 0xf8 ${'$'}${'$'} >/dev/null 2>&1 || true
fi
"""

    const val LIBNOSANDBOX_C = """/* libnosandbox.c: intercepts prctl(PR_SET_SECCOMP) and namespace flags in unshare() under PRoot */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>
#include <sys/prctl.h>
#include <sched.h>
#include <errno.h>

#ifndef PR_SET_SECCOMP
#define PR_SET_SECCOMP 22
#endif

#ifndef CLONE_NEWUSER
#define CLONE_NEWUSER 0x10000000
#endif
#ifndef CLONE_NEWNS
#define CLONE_NEWNS 0x00020000
#endif
#ifndef CLONE_NEWPID
#define CLONE_NEWPID 0x20000000
#endif
#ifndef CLONE_NEWNET
#define CLONE_NEWNET 0x40000000
#endif
#ifndef CLONE_NEWIPC
#define CLONE_NEWIPC 0x08000000
#endif
#ifndef CLONE_NEWUTS
#define CLONE_NEWUTS 0x04000000
#endif
#ifndef CLONE_NEWCGROUP
#define CLONE_NEWCGROUP 0x02000000
#endif

int prctl(int option, unsigned long arg2, unsigned long arg3, unsigned long arg4, unsigned long arg5) {
    static int (*real_prctl)(int, unsigned long, unsigned long, unsigned long, unsigned long) = NULL;
    if (!real_prctl) {
        real_prctl = (int (*)(int, unsigned long, unsigned long, unsigned long, unsigned long))dlsym(RTLD_NEXT, "prctl");
    }
    if (option == PR_SET_SECCOMP) {
        /* Intercept seccomp sandbox enablement: pretend success to avoid SIGSYS in PRoot */
        return 0;
    }
    return real_prctl ? real_prctl(option, arg2, arg3, arg4, arg5) : 0;
}

int unshare(int flags) {
    static int (*real_unshare)(int) = NULL;
    if (!real_unshare) {
        real_unshare = (int (*)(int))dlsym(RTLD_NEXT, "unshare");
    }
    /* Mask out namespaces that cannot be created in unprivileged PRoot */
    int masked_flags = flags & ~(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP);
    if (masked_flags == 0) {
        return 0;
    }
    int ret = real_unshare ? real_unshare(masked_flags) : 0;
    if (ret != 0 && (errno == EPERM || errno == EINVAL || errno == EACCES)) {
        return 0;
    }
    return ret;
}
"""

    val CHROMIUM_ELECTRON_BINARIES = listOf(
        "chromium",
        "google-chrome",
        "google-chrome-stable",
        "brave",
        "brave-browser",
        "electron",
        "code",
        "code-oss",
        "antigravity"
    )

    fun generateChromiumWrapper(binaryName: String): String = """#!/bin/bash
# PRoot wrapper for $binaryName: forces --no-sandbox --disable-dev-shm-usage (TASK-036)
REAL_BIN="/usr/bin/$binaryName"
if [ ! -x "${'$'}REAL_BIN" ]; then
    REAL_BIN="${'$'}(which -a $binaryName 2>/dev/null | grep -v '^/usr/local/bin/$binaryName' | head -n 1)"
fi
if [ -z "${'$'}REAL_BIN" ]; then
    echo "alw: $binaryName is not installed in this rootfs" >&2
    exit 127
fi

export ELECTRON_OZONE_PLATFORM_HINT="${'$'}{ELECTRON_OZONE_PLATFORM_HINT:-wayland}"
export QTWEBENGINE_DISABLE_SANDBOX=1

has_nosandbox=0
has_nodevshm=0
has_ozone=0
has_userdatadir=0
for arg in "${'$'}@"; do
    if [ "${'$'}arg" = "--no-sandbox" ]; then has_nosandbox=1; fi
    if [ "${'$'}arg" = "--disable-dev-shm-usage" ]; then has_nodevshm=1; fi
    case "${'$'}arg" in
        --ozone-platform*) has_ozone=1 ;;
        --user-data-dir*) has_userdatadir=1 ;;
    esac
done

EXTRA_ARGS=""
if [ "${'$'}has_nosandbox" -eq 0 ]; then
    EXTRA_ARGS="${'$'}EXTRA_ARGS --no-sandbox"
fi
if [ "${'$'}has_nodevshm" -eq 0 ]; then
    EXTRA_ARGS="${'$'}EXTRA_ARGS --disable-dev-shm-usage"
fi
if [ "${'$'}has_ozone" -eq 0 ] && [ -n "${'$'}WAYLAND_DISPLAY" ]; then
    EXTRA_ARGS="${'$'}EXTRA_ARGS --ozone-platform=wayland"
fi
if [ "${'$'}has_userdatadir" -eq 0 ] && [ "${'$'}(id -u 2>/dev/null || echo 0)" -eq 0 ]; then
    case "$binaryName" in
        code|code-oss|antigravity)
            EXTRA_ARGS="${'$'}EXTRA_ARGS --user-data-dir=${'$'}{HOME:-/home/alw}/.config/$binaryName-root"
            ;;
    esac
fi

# LD_FAST only: glibc's stub resolver reads /etc/resolv.conf through inlined
# syscall instructions that LD_PRELOAD cannot trap, so it falls back to the
# built-in 127.0.0.1:53 nameserver and every lookup fails with
# ERR_NAME_NOT_RESOLVED (the URL bar updates but pages never load). Chromium's
# own AsyncDns client reads resolv.conf with plain open(), which the preload
# DOES translate, so DNS works again. PRoot needs no such flag: ptrace traps the
# resolver's syscalls directly. Electron/`code` share the same stack.
case "$binaryName" in
    chromium|google-chrome|google-chrome-stable|brave|brave-browser|code|code-oss|antigravity|electron)
        if [ -n "${'$'}ALW_LD_FAST_ACTIVE" ]; then
            EXTRA_ARGS="${'$'}EXTRA_ARGS --disable-gpu-sandbox --enable-features=AsyncDns --dns-over-https-mode=off"
        fi
        ;;
esac

# TASK-040: Delegate to alw-app-exec for crash isolation if ALW_ISOLATED is not set.
# TASK-054: Do NOT export ALW_ISOLATED here — alw-app-exec's app_spawn socket gate
# requires ALW_ISOLATED to be UNSET, and ProotAppLauncher already injects
# ALW_ISOLATED=1 inside the isolated spawn's env to stop recursive delegation.
# Exporting it here silently disabled app_spawn and dropped every wrapped app
# into the direct-exec fallback (no isolation, no PRoot domain).
if [ -z "${'$'}ALW_ISOLATED" ] && [ -x /usr/local/bin/alw-app-exec ]; then
    exec /usr/local/bin/alw-app-exec "${'$'}REAL_BIN" ${'$'}EXTRA_ARGS "${'$'}@"
fi

exec "${'$'}REAL_BIN" ${'$'}EXTRA_ARGS "${'$'}@"
"""

    const val ALW_APP_EXEC_SHIM = """#!/bin/sh
# ALW Isolated App Executor (TASK-040)
# Requests the Android host service to spawn the target command in a dedicated,
# isolated PRoot instance with its own independent ptrace domain.
# This prevents application crashes or seccomp panics from bringing down Hyprland.
#
# TASK-054: PRoot app_spawn isolation is strictly for ExecutionBackend.PROOT
# profiles. Under an LD_FAST session (ALW_LD_FAST_ACTIVE=1) the socket gate
# stays closed and the app falls through to alw-gui-run: it then execs inside
# the current session tree, where the inherited libvfs_preload.so + ld_fast
# router keep it on the fast LD_FAST path instead of dragging it into a slow
# PRoot domain. ProotAppLauncher enforces the same rule host-side (stale
# guest shims get an explicit refusal and the same alw-gui-run fallback).
SOCK="${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}/alw-host.sock"

if [ -z "${'$'}1" ]; then
    echo "Usage: alw-app-exec <command> [args...]" >&2
    exit 1
fi

if [ -S "${'$'}SOCK" ] && [ -z "${'$'}ALW_ISOLATED" ] && [ -z "${'$'}ALW_LD_FAST_ACTIVE" ]; then
    RESP="${'$'}(python3 - "${'$'}SOCK" "${'$'}@" <<'ALWPY'
import socket, sys
path = sys.argv[1]
cmd = " ".join(sys.argv[2:])
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(5)
try:
    s.connect(path)
    s.sendall(f"app_spawn {cmd}\n".encode())
    out = b""
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        out += chunk
    resp = out.decode(errors="replace").strip()
    if resp.startswith("ok=1"):
        print(resp)
        sys.exit(0)
    else:
        sys.stderr.write(f"alw-app-exec: host returned {resp}\n")
        sys.exit(1)
except Exception as e:
    sys.stderr.write(f"alw-app-exec: connection error: {e}\n")
    sys.exit(2)
ALWPY
    )"
    if [ $? -eq 0 ]; then
        exit 0
    fi
fi

# Fallback: run directly in the current session. PROOT: no host bridge or
# isolation gate hit. LD_FAST: wrapped desktop apps stay on the ld_fast router
# (TASK-054 — PRoot app_spawn isolation is PROOT-only).
exec alw-gui-run "${'$'}@"
"""

    const val ALW_GUI_RUN_SHIM = """#!/bin/sh
# ALW: launch a GUI client against the nested compositor's Wayland socket.
# Hyprland does not always propagate WAYLAND_DISPLAY to exec_cmd children, and the
# bridge owns wayland-0 while the compositor takes the next free name; resolve the
# newest compositor socket explicitly before exec.
RUNTIME="${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}"
# Re-resolve WAYLAND_DISPLAY when it is empty, its socket is missing, OR it points
# at the OUTER Android bridge socket (wayland-0). The nested compositor (Hyprland)
# takes the next free name (wayland-1+); children must target THAT socket, not the
# bridge. Prefer the newest non-wayland-0 compositor socket.
if [ -z "${'$'}WAYLAND_DISPLAY" ] || [ ! -S "${'$'}RUNTIME/${'$'}WAYLAND_DISPLAY" ] || [ "${'$'}WAYLAND_DISPLAY" = "wayland-0" ]; then
    SOCK="$(ls -t "${'$'}RUNTIME"/wayland-* 2>/dev/null | grep -v '\\.lock${'$'}' | grep -v '/wayland-0${'$'}' | head -1)"
    if [ -z "${'$'}SOCK" ]; then
        SOCK="$(ls -t "${'$'}RUNTIME"/wayland-* 2>/dev/null | grep -v '\\.lock${'$'}' | head -1)"
    fi
    if [ -n "${'$'}SOCK" ]; then
        WAYLAND_DISPLAY="$(basename "${'$'}SOCK")"
        export WAYLAND_DISPLAY
    fi
fi

# Modular environment scripts: source all /etc/alw/env.d/*.sh in lexical order
if [ -d /etc/alw/env.d ]; then
    for f in /etc/alw/env.d/*.sh; do
        if [ -r "${'$'}f" ]; then
            . "${'$'}f"
        fi
    done
fi

# TASK-036 Phase 3: Firefox isolation. Scoped to the Firefox binary path so no other
# guest app loses its sandbox; a Firefox SIGSYS/SIGBUS must not take the rice down.
case "${'$'}1" in
    */firefox|*/firefox-bin|firefox|alw-firefox)
        export MOZ_DISABLE_CONTENT_SANDBOX=1
        export MOZ_ENABLE_WAYLAND=1
        ;;
esac

exec "${'$'}@"
"""

    /**
     * kitty shim (precedes /usr/bin in PATH).
     *
     * Under LD_FAST, kitty's Go helper `kitten` bypasses the ld_fast exec router
     * (Go issues raw execve syscalls), so two of its codepaths break:
     *
     *  * `kitten __watch_conf__ ...` stats the *virtual* config path
     *    (/home/alw/.config/kitty/kitty.conf) which does not exist on the host and
     *    aborts with "No directories to watch provided", killing kitty at startup.
     *  * `kitten run-shell ...` execs /bin/sh without translation, so Android's
     *    bionic linker tries to load the guest libc and dies with
     *    "CANNOT LINK EXECUTABLE ... has bad ELF magic".
     *
     * Disabling the config watcher (auto_reload_config=-1) and kitty's
     * shell-integration wrapper (shell_integration=disabled) avoids both, and
     * kitty then spawns the shell directly through the ld_fast router. The user's
     * own kitty.conf is left untouched; these are command-line overrides only and
     * are skipped when the user already passed the same option.
     */
    const val KITTY_SHIM = """#!/bin/sh
# ALW LD_FAST kitty shim: bypass kitty's Go `kitten` helper paths that break under
# the ld_fast preload (Go bypasses the exec router). See RiceShimGenerator.KITTY_SHIM.
# TASK-050 AC-04: the session tree inherits the host profile root as its CWD
# (LdFastRunner workingDir), so every terminal opened from it would spawn its
# shell in /data/data/.../archlinux-default. Move to ${'$'}HOME first: the VFS chdir
# hook translates /home/alw onto the host rootfs and getcwd() reverse-
# translates, so the shell prompt reports /home/alw.
if [ -n "${'$'}HOME" ] && [ -d "${'$'}HOME" ]; then cd "${'$'}HOME" 2>/dev/null || true; fi
case "${'$'}1" in
    +*) exec /usr/bin/kitty "${'$'}@";;
esac
case " ${'$'}* " in
    *" --version "*|*" --help "*|*" -h "*|*" --debug-config "*) exec /usr/bin/kitty "${'$'}@";;
esac
has_si=0
has_reload=0
for a in "${'$'}@"; do
    case "${'$'}a" in
        shell_integration=*|--shell-integration=*) has_si=1;;
        auto_reload_config=*|--auto-reload-config=*) has_reload=1;;
    esac
done
if [ "${'$'}has_reload" = 0 ]; then set -- -o auto_reload_config=-1 "${'$'}@"; fi
if [ "${'$'}has_si" = 0 ]; then set -- -o shell_integration=disabled "${'$'}@"; fi
exec /usr/bin/kitty "${'$'}@"
"""

    /**
     * cliphist shim (precedes /usr/bin in PATH).
     *
     * cliphist is a Go binary whose raw syscalls bypass libvfs_preload.so under LD_FAST,
     * causing `mkdir /home: read-only file system` when creating its cache DB. Pointing
     * XDG_CACHE_HOME at the real host-writable fakefs temp directory fixes it cleanly.
     */
    const val CLIPHIST_SHIM = """#!/bin/sh
if [ -n "${'$'}ALW_LD_FAST_FAKEFS" ]; then
    export XDG_CACHE_HOME="${'$'}ALW_LD_FAST_FAKEFS/tmp/cliphist-cache"
fi
exec /usr/bin/cliphist "${'$'}@"
"""

    const val ALW_HOST_QUERY_SHIM = """#!/bin/sh
# ALW host bridge query helper (TASK-025).
# Usage: alw-host-query "battery" | alw-host-query "volume get" ...
SOCK="${'$'}{XDG_RUNTIME_DIR:-/tmp/rt}/alw-host.sock"
if [ ! -S "${'$'}SOCK" ]; then
    echo "alw-host-query: host bridge unavailable" >&2
    exit 3
fi
exec python3 - "${'$'}SOCK" "${'$'}*" <<'ALWPY'
import socket, sys
path, cmd = sys.argv[1], sys.argv[2]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3)
try:
    s.connect(path)
    s.sendall((cmd + "\n").encode())
    out = b""
    while True:
        chunk = s.recv(4096)
        if not chunk:
            break
        out += chunk
    sys.stdout.write(out.decode(errors="replace"))
except OSError as exc:
    sys.stderr.write(f"alw-host-query: {exc}\n")
    sys.exit(3)
ALWPY
"""

    const val BRIGHTNESSCTL_SHIM = """#!/bin/sh
# ALW PRoot shim: brightnessctl -> Android host bridge (TASK-025)
SYS="/sys/class/backlight/alw_backlight"

read_attr() {
    if [ -r "${'$'}SYS/${'$'}1" ]; then
        tr -d '\n' < "${'$'}SYS/${'$'}1"
    else
        alw-host-query "brightness get" 2>/dev/null | sed -n 's/^brightness=//p'
    fi
}

MAX="$(read_attr max_brightness)"
[ -n "${'$'}MAX" ] || MAX=100

MACHINE=0
SKIP_NEXT=0
ARGS=""
for a in "${'$'}@"; do
    if [ "${'$'}SKIP_NEXT" = "1" ]; then SKIP_NEXT=0; continue; fi
    case "${'$'}a" in
        -m|--machine-readable) MACHINE=1 ;;
        -d|--device) SKIP_NEXT=1 ;;
        -q|--quiet|-s|--save|-r|--restore) ;;
        *) ARGS="${'$'}ARGS ${'$'}a" ;;
    esac
done
set -- ${'$'}ARGS

CMD="${'$'}{1:-get}"

print_value() {
    VAL="$(read_attr brightness)"
    [ -n "${'$'}VAL" ] || VAL=0
    PCT=$(( VAL * 100 / MAX ))
    if [ "${'$'}MACHINE" = "1" ]; then
        echo "alw_backlight,backlight,${'$'}VAL,${'$'}PCT%"
    else
        echo "${'$'}VAL"
    fi
}

case "${'$'}CMD" in
    get) print_value ;;
    max) echo "${'$'}MAX" ;;
    info)
        VAL="$(read_attr brightness)"
        echo "Device 'alw_backlight' of class 'backlight':"
        echo "    Current brightness: ${'$'}VAL ($(( VAL * 100 / MAX ))%)"
        echo "    Max brightness: ${'$'}MAX"
        ;;
    set)
        SHIFT="${'$'}2"
        if [ -z "${'$'}SHIFT" ]; then echo "brightnessctl: missing value" >&2; exit 1; fi
        CUR="$(read_attr brightness)"; [ -n "${'$'}CUR" ] || CUR=0
        PCT=$(( CUR * 100 / MAX ))
        NUM=""
        case "${'$'}SHIFT" in
            +*) NUM="${'$'}{SHIFT#+}"; NUM="${'$'}{NUM%%%*}"; TARGET=$(( PCT + NUM )) ;;
            -*%) NUM="${'$'}{SHIFT%\%-}"; NUM="${'$'}{NUM#-}"; TARGET=$(( PCT - NUM )) ;;
            *%) NUM="${'$'}{SHIFT%%%}"; TARGET="${'$'}NUM" ;;
            *) TARGET="${'$'}SHIFT" ;;
        esac
        case "${'$'}TARGET" in
            ''|*[!0-9]*) echo "brightnessctl: invalid value '${'$'}SHIFT'" >&2; exit 1 ;;
        esac
        [ "${'$'}TARGET" -lt 0 ] && TARGET=0
        [ "${'$'}TARGET" -gt 100 ] && TARGET=100
        alw-host-query "brightness set ${'$'}TARGET" > /dev/null 2>&1 || exit 3
        ;;
    *) echo "brightnessctl: unsupported invocation: ${'$'}*" >&2; exit 1 ;;
esac
exit 0
"""

    const val WPCTL_SHIM = """#!/bin/sh
# ALW PRoot shim: wpctl -> Android host bridge (TASK-025)
CMD="${'$'}1"
shift 2>/dev/null

volume_state() {
    RESP="$(alw-host-query "volume get" 2>/dev/null)" || exit 3
    VOL="$(echo "${'$'}RESP" | sed -n 's/^volume=//p')"
    MUTED="$(echo "${'$'}RESP" | sed -n 's/^muted=//p')"
    [ -n "${'$'}VOL" ] || VOL=0
}

case "${'$'}CMD" in
    get-volume)
        volume_state
        CUR=$(awk -v v="${'$'}VOL" 'BEGIN { printf "%.2f", v / 100 }')
        if [ "${'$'}MUTED" = "1" ]; then
            echo "Volume: ${'$'}CUR [MUTED]"
        else
            echo "Volume: ${'$'}CUR"
        fi
        ;;
    set-volume)
        shift
        VALUE="${'$'}1"
        if [ -z "${'$'}VALUE" ]; then echo "wpctl: missing volume" >&2; exit 1; fi
        volume_state
        CUR="${'$'}VOL"
        case "${'$'}VALUE" in
            *%+) STEP="${'$'}{VALUE%%%+}"; NEW=$(( CUR + STEP )) ;;
            *%-) STEP="${'$'}{VALUE%%%-}"; NEW=$(( CUR - STEP )) ;;
            *%) NEW="${'$'}{VALUE%%%}" ;;
            *) NEW=$(awk -v v="${'$'}VALUE" 'BEGIN { printf "%d", v * 100 }') ;;
        esac
        [ "${'$'}NEW" -lt 0 ] && NEW=0
        [ "${'$'}NEW" -gt 100 ] && NEW=100
        alw-host-query "volume set ${'$'}NEW" > /dev/null 2>&1 || exit 3
        ;;
    set-mute)
        shift
        STATE="${'$'}1"
        case "${'$'}STATE" in
            1|on|true) alw-host-query "volume mute 1" > /dev/null 2>&1 || exit 3 ;;
            0|off|false) alw-host-query "volume mute 0" > /dev/null 2>&1 || exit 3 ;;
            toggle) alw-host-query "volume mute toggle" > /dev/null 2>&1 || exit 3 ;;
            *) echo "wpctl: invalid mute state '${'$'}STATE'" >&2; exit 1 ;;
        esac
        ;;
    status|inspect|list|help|--help|-h)
        echo "PipeWire 'wpctl' ALW shim (Android STREAM_MUSIC)"
        ;;
    *)
        echo "wpctl: unsupported command '${'$'}CMD'" >&2
        exit 1
        ;;
esac
exit 0
"""

    const val PAMIXER_SHIM = """#!/bin/sh
# ALW PRoot shim: pamixer -> Android host bridge (TASK-025)
ACTION=""
VALUE=""

read_volume() {
    RESP="$(alw-host-query "volume get" 2>/dev/null)" || exit 3
    VOL="$(echo "${'$'}RESP" | sed -n 's/^volume=//p')"
    MUTED="$(echo "${'$'}RESP" | sed -n 's/^muted=//p')"
    [ -n "${'$'}VOL" ] || VOL=0
}

while [ ${'$'}# -gt 0 ]; do
    case "${'$'}1" in
        --get-volume|-g) read_volume; echo "${'$'}VOL"; exit 0 ;;
        --get-mute) read_volume; [ "${'$'}MUTED" = "1" ] && echo true || echo false; exit 0 ;;
        --set-volume) ACTION="set"; VALUE="${'$'}2"; shift ;;
        -i|--increase) ACTION="inc"; VALUE="${'$'}2"; shift ;;
        -d|--decrease) ACTION="dec"; VALUE="${'$'}2"; shift ;;
        -t|--toggle-mute) ACTION="toggle" ;;
        -m|--mute) ACTION="mute" ;;
        -u|--unmute) ACTION="unmute" ;;
        *) ;;
    esac
    shift
done

case "${'$'}ACTION" in
    set) alw-host-query "volume set ${'$'}VALUE" > /dev/null 2>&1 || exit 3 ;;
    inc) alw-host-query "volume step +${'$'}VALUE" > /dev/null 2>&1 || exit 3 ;;
    dec) alw-host-query "volume step -${'$'}VALUE" > /dev/null 2>&1 || exit 3 ;;
    toggle) alw-host-query "volume mute toggle" > /dev/null 2>&1 || exit 3 ;;
    mute) alw-host-query "volume mute 1" > /dev/null 2>&1 || exit 3 ;;
    unmute) alw-host-query "volume mute 0" > /dev/null 2>&1 || exit 3 ;;
    "") read_volume; echo "${'$'}VOL" ;;
esac
exit 0
"""

    const val NMCLI_SHIM = """#!/bin/sh
# ALW PRoot shim: nmcli -> Android host bridge (TASK-025)
RESP="$(alw-host-query "network" 2>/dev/null)"
CONNECTED="$(echo "${'$'}RESP" | sed -n 's/^connected=//p')"
SSID="$(echo "${'$'}RESP" | sed -n 's/^ssid=//p')"
SIGNAL="$(echo "${'$'}RESP" | sed -n 's/^signal=//p')"
IP="$(echo "${'$'}RESP" | sed -n 's/^ip=//p')"
TRANSPORT="$(echo "${'$'}RESP" | sed -n 's/^transport=//p')"
[ -n "${'$'}TRANSPORT" ] || TRANSPORT="none"
[ -n "${'$'}SIGNAL" ] || SIGNAL=0

TERSE=0
case " ${'$'}* " in
    *" -t "*|*" --terse "*) TERSE=1 ;;
esac

case "${'$'}{1:-}" in
    general)
        if [ "${'$'}2" = "status" ]; then
            if [ "${'$'}CONNECTED" = "1" ]; then STATE="connected"; CONN="full"; else STATE="disconnected"; CONN="none"; fi
            echo "STATE         CONNECTIVITY  WIFI-HW  WIFI     WWAN-HW  WWAN"
            echo "${'$'}STATE  ${'$'}CONN       enabled  enabled  enabled  enabled"
        fi
        exit 0
        ;;
esac

case "${'$'}*" in
    *"dev wifi"*)
        if [ "${'$'}CONNECTED" = "1" ] && [ -n "${'$'}SSID" ]; then
            if [ "${'$'}TERSE" = "1" ]; then echo "yes:${'$'}SSID"; else echo "${'$'}SSID"; fi
        elif [ "${'$'}TERSE" = "1" ]; then
            echo "no:"
        fi
        ;;
    *"connection show"*)
        if [ "${'$'}CONNECTED" = "1" ]; then
            echo "ALW-Host:${'$'}TRANSPORT:wlan0"
        fi
        ;;
    *"device status"*)
        echo "wlan0  wifi  connected"
        ;;
    *)
        echo "ALW nmcli shim (ssid=${'$'}SSID signal=${'$'}SIGNAL ip=${'$'}IP)"
        ;;
esac
exit 0
"""

    const val FAKEROOT_SHIM = """#!/bin/bash
# PRoot Rice Compatibility Shim for fakeroot -> fakeroot-tcp
if command -v fakeroot-tcp >/dev/null 2>&1; then
    exec fakeroot-tcp "${'$'}@"
elif [ -x /usr/bin/fakeroot-tcp ]; then
    exec /usr/bin/fakeroot-tcp "${'$'}@"
elif [ -x /usr/bin/fakeroot ]; then
    exec /usr/bin/fakeroot "${'$'}@"
else
    # Guest applications render on the Adreno 825 through Turnip + Zink (Kopper).
    # The compositor itself stays on kms_swrast (GBM EGL init fails with zink on the
    # PRoot virtual DRM node), so the accelerated path is applied per application.
    export VK_ICD_FILENAMES="${'$'}{VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}"
    export VK_DRIVER_FILES="${'$'}{VK_DRIVER_FILES:-${'$'}VK_ICD_FILENAMES}"
    export MESA_LOADER_DRIVER_OVERRIDE=zink
    export GALLIUM_DRIVER=zink
    export LIBGL_ALWAYS_SOFTWARE=0
    export TU_DEBUG="${'$'}{TU_DEBUG:-noconform,noubwc}"
    export MESA_VK_WSI_PRESENT_MODE="${'$'}{MESA_VK_WSI_PRESENT_MODE:-immediate}"
    export MESA_GL_VERSION_OVERRIDE="${'$'}{MESA_GL_VERSION_OVERRIDE:-4.6}"

    exec "${'$'}@"
fi
"""

    const val MAKEPKG_SHIM = """#!/bin/bash
# PRoot Rice Compatibility Shim for makepkg injecting -A
REAL_MAKEPKG="/usr/bin/makepkg"
if [ ! -x "${'$'}REAL_MAKEPKG" ]; then
    REAL_MAKEPKG="${'$'}(which -a makepkg 2>/dev/null | grep -v '^/usr/local/bin/makepkg' | head -n 1)"
fi

has_ignorearch=0
for arg in "${'$'}@"; do
    if [ "${'$'}arg" = "-A" ] || [ "${'$'}arg" = "--ignorearch" ]; then
        has_ignorearch=1
        break
    fi
done

if [ "${'$'}has_ignorearch" -eq 1 ]; then
    exec "${'$'}REAL_MAKEPKG" "${'$'}@"
else
    exec "${'$'}REAL_MAKEPKG" -A "${'$'}@"
fi
"""

    /**
     * TASK-036 Phase 3: Firefox launcher that isolates the guest app from the rice.
     *
     * A Firefox `SIGSYS` (content sandbox) or `SIGBUS` (`/dev/shm` / memfd) must only
     * kill Firefox. The sandbox is disabled for Firefox alone (never globally) and
     * the Wayland backend is pinned so Ozone picks the nested compositor socket.
     *
     * TASK-048: VA-API hardware decode wiring (scoped to Firefox only). Exports
     * MOZ_DRM_DEVICE=/dev/kgsl-3d0 (when TERMUX_VA_BRIDGE=1 or when the KGSL node
     * exists) and appends libtva_drm_shim_wayland.so to LD_PRELOAD (preserving the
     * inherited libvfs_preload.so FIRST) so Firefox's libdrm path on /dev/kgsl-3d0
     * works under LD_FAST and about:support reports Hardware Decoding = Supported.
     * The libtva_drm_shim_wayland.so interposer is NOT added globally to Hyprland.
     */
    const val FIREFOX_SHIM = """#!/bin/bash
# ALW Firefox runtime wrapper (TASK-036): guest-only sandbox/shm hardening.
export MOZ_DISABLE_CONTENT_SANDBOX=1
export MOZ_ENABLE_WAYLAND=1
export MOZ_WAYLAND_USE_EGL=1
export MOZ_X11_EGL=1

# TASK-048: VA-API hardware decode wiring (scoped to Firefox only).
# Export MOZ_DRM_DEVICE=/dev/kgsl-3d0 so Firefox's DRM/glxtest path targets the
# Adreno 825 KGSL node; about:support then reports Hardware Decoding = Supported.
if [ "${'$'}{TERMUX_VA_BRIDGE:-0}" = "1" ] || [ -e /dev/kgsl-3d0 ]; then
    export MOZ_DRM_DEVICE=/dev/kgsl-3d0
fi

# Append the termuxva libdrm interposer to LD_PRELOAD, preserving the inherited
# libvfs_preload.so FIRST. Use the host rootfs path when ALW_LD_FAST_ROOT is set,
# falling back to the guest path; only append when the file exists and is not
# already present in LD_PRELOAD (idempotent re-export).
SHIM=""
if [ -n "${'$'}ALW_LD_FAST_ROOT" ]; then
    SHIM="${'$'}{ALW_LD_FAST_ROOT}/usr/lib/libtva_drm_shim_wayland.so"
else
    SHIM="/usr/lib/libtva_drm_shim_wayland.so"
fi
if [ -f "${'$'}SHIM" ]; then
    # Colon-pad BOTH ends (TASK-054): the pattern must also match an entry at the
    # HEAD of the list. The isolated PROOT spawn preloads the guest-path shim via
    # ProotRunner (LD_PRELOAD="/usr/lib/libtva_drm_shim_wayland.so"); without the
    # leading colon the re-export duplicated the entry.
    case ":${'$'}{LD_PRELOAD:-}:" in
        *:"${'$'}SHIM":*) ;;
        *)
            if [ -n "${'$'}LD_PRELOAD" ]; then
                export LD_PRELOAD="${'$'}LD_PRELOAD:${'$'}SHIM"
            else
                export LD_PRELOAD="${'$'}SHIM"
            fi
            ;;
    esac
fi

BIN=""
for candidate in /usr/lib/firefox/firefox /usr/bin/firefox-bin /usr/lib/firefox-developers/firefox; do
    if [ -x "${'$'}candidate" ]; then BIN="${'$'}candidate"; break; fi
done
if [ -z "${'$'}BIN" ]; then
    BIN="$(which -a firefox 2>/dev/null | grep -v '^/usr/local/bin/firefox' | head -n 1)"
fi
if [ -z "${'$'}BIN" ]; then
    echo "alw-firefox: Firefox is not installed in this rootfs" >&2
    exit 127
fi

# /dev/shm must be writable; FakeFsManager (TASK-019) binds an app-private tmpfs.
if [ ! -w /dev/shm ] 2>/dev/null; then
    echo "alw-firefox: /dev/shm is not writable; Firefox will abort (SIGBUS)" >&2
fi

# TASK-040: Delegate to alw-app-exec for crash isolation if ALW_ISOLATED is not set.
# TASK-054: Do NOT export ALW_ISOLATED here — alw-app-exec's app_spawn socket gate
# requires ALW_ISOLATED to be UNSET, and ProotAppLauncher already injects
# ALW_ISOLATED=1 inside the isolated spawn's env to stop recursive delegation.
# Exporting it here silently disabled app_spawn and dropped every wrapped app
# into the direct-exec fallback (no isolation, no PRoot domain).
if [ -z "${'$'}ALW_ISOLATED" ] && [ -x /usr/local/bin/alw-app-exec ]; then
    exec /usr/local/bin/alw-app-exec "${'$'}BIN" "${'$'}@"
fi

exec "${'$'}BIN" "${'$'}@"
"""

    /**
     * TASK-054 round 7: the wrapper script installed over Firefox's bundled
     * `gfxtest` (the pristine ELF is kept as `gfxtest.real`).
     *
     * Why: on the KGSL-only Adreno environment the bundled `gfxtest glx`
     * probe reports `MESA_ACCELERATED=FALSE` and omits `DRM_RENDERDEVICE`,
     * which makes gfxInfo blocklist hardware video decoding — about:support
     * "Hardware Decoding" stays red even though the termux-va bridge is
     * healthy. The patch below was verified on the Xiaomi Pad 8 (2026-12-09):
     * about:support reports Hardware Decoding Supported for H264/VP9/AV1/HEVC
     * and Hardware Encoding Supported for H264/VP9/HEVC.
     *
     * Logic: non-glx invocations exec the pristine binary untouched; the glx
     * probe runs the binary without the `-f <fd>` output descriptor (stdout
     * capture), rewrites `MESA_ACCELERATED`/`FALSE` -> `.../TRUE`, appends
     * `DRM_RENDERDEVICE`/`/dev/kgsl-3d0` when the probe omits it, writes the
     * patched report back on the original descriptor (stdout when no `-f`)
     * and preserves the pristine exit code.
     */
    const val ALW_GFXTEST_WRAPPER = """#!/usr/bin/bash
# ALW Firefox gfxtest wrapper (TASK-054 round 7; verified on Xiaomi Pad 8
# 2026-12-09: about:support HW decode H264/VP9/AV1/HEVC + HW encode
# H264/VP9/HEVC green). The pristine ELF is kept at gfxtest.real.
# Non-glx probes pass straight through; the glx probe's report is patched
# (MESA_ACCELERATED FALSE->TRUE + DRM_RENDERDEVICE /dev/kgsl-3d0 append)
# before it is handed back on the original -f descriptor (or stdout).
if [ "${'$'}1" != "glx" ]; then
    exec /usr/lib/firefox/gfxtest.real "${'$'}@"
fi
out_fd=""
args=()
while [ ${'$'}# -gt 0 ]; do
    if [ "${'$'}1" = "-f" ] && [ ${'$'}# -ge 2 ]; then
        out_fd="${'$'}2"
        shift 2
    else
        args+=("${'$'}1")
        shift
    fi
done
raw=${'$'}(/usr/lib/firefox/gfxtest.real "${'$'}{args[@]}")
rc=${'$'}?
patched=${'$'}(printf "%s\n" "${'$'}raw" | sed "/^MESA_ACCELERATED${'$'}/{n;s/^FALSE${'$'}/TRUE/;}")
if ! printf "%s\n" "${'$'}patched" | grep -q "^DRM_RENDERDEVICE${'$'}"; then
    patched=${'$'}(printf "%s\nDRM_RENDERDEVICE\n/dev/kgsl-3d0" "${'$'}patched")
fi
if [ -n "${'$'}out_fd" ]; then
    eval "printf \"%s\n\" \"\${'$'}patched\" >&${'$'}out_fd"
else
    printf "%s\n" "${'$'}patched"
fi
exit ${'$'}rc
"""

    /**
     * TASK-054 round 7: idempotent installer for [ALW_GFXTEST_WRAPPER].
     *
     * - Firefox absent          -> no-op (exit 0)
     * - gfxtest already wrapped -> no-op (the wrapper is a shell script, its
     *   first bytes are not the ELF magic)
     * - gfxtest is the pristine ELF (pacman just installed/upgraded firefox)
     *   -> move it to gfxtest.real and install the wrapper in its place
     *
     * Wired as the pacman PostTransaction hook
     * /etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook (see
     * [ALW_FIREFOX_GFXTEST_HOOK]) so every Firefox install/upgrade
     * re-applies the patch, and re-run by the provisioning script + every
     * session start ([installFirefoxVaApiSystemFixes]).
     */
    val ALW_WRAP_FIREFOX_GFXTEST = """#!/usr/bin/bash
# ALW Firefox gfxtest wrapper installer (TASK-054 round 7).
# Idempotent: only wraps the pristine ELF gfxtest binary; re-running after
# a Firefox upgrade (pacman restores the ELF) re-applies the wrapper.
set -u

GFXTEST="/usr/lib/firefox/gfxtest"
REAL="/usr/lib/firefox/gfxtest.real"

# Firefox absent -> nothing to wrap.
[ -f "${'$'}GFXTEST" ] || exit 0

# Only wrap the pristine ELF binary — never an already-installed wrapper
# (a wrapper is a shell script, its first bytes are not the ELF magic).
magic="${'$'}(head -c 4 "${'$'}GFXTEST" 2>/dev/null | od -An -tx1 | tr -d ' \n')"
if [ "${'$'}magic" != "7f454c46" ]; then
    exit 0
fi

mv "${'$'}GFXTEST" "${'$'}REAL"

cat > "${'$'}GFXTEST" <<'ALW_GFXTEST_WRAPPER_EOF'
${ALW_GFXTEST_WRAPPER.trimEnd()}
ALW_GFXTEST_WRAPPER_EOF

chmod 0755 "${'$'}GFXTEST"
exit 0
"""

    /**
     * TASK-054 round 7: ALPM hook that re-applies the gfxtest wrapper on
     * every Firefox install/upgrade (PostTransaction). The hook file lives
     * outside the firefox package payload, so it survives package updates.
     */
    const val ALW_FIREFOX_GFXTEST_HOOK = """[Trigger]
Type = Package
Operation = Install
Operation = Upgrade
Target = firefox

[Action]
Description = Re-applying the ALW Firefox gfxtest VA-API wrapper (TASK-054)
When = PostTransaction
Exec = /usr/local/bin/alw-wrap-firefox-gfxtest
"""

    /**
     * TASK-054 round 7: Firefox AutoConfig vendor pointer. Firefox loads
     * every JS file under `<app>/defaults/pref/` at startup; this vendor
     * pointer activates `alw-vaapi.cfg` (plain text, obscure_value=0). Both
     * files are ALW-owned (not part of the pacman firefox payload), so they
     * survive upgrades.
     */
    const val ALW_FIREFOX_AUTOCONFIG_JS = """// ALW system-wide Firefox VA-API / WebRender autoconfig (TASK-054).
// Firefox loads every <app>/defaults/pref/*.js at startup; this vendor
// pointer activates alw-vaapi.cfg sitting next to the application binary
// (obscure_value=0 -> plain-text config whose first line must be a
// comment). Both files are ALW-owned — they are not part of the pacman
// firefox payload, so they survive Firefox upgrades untouched.
pref("general.config.filename", "alw-vaapi.cfg");
pref("general.config.obscure_value", 0);
"""

    /**
     * TASK-054 round 7: system-wide VA-API / WebRender defaults applied via
     * the AutoConfig vendor mechanism (defaultPref — user prefs keep
     * precedence, non-destructive to per-profile user.js). First line must
     * be a comment because obscure_value=0.
     */
    const val ALW_FIREFOX_VAAPI_CFG = """// ALW system-wide VA-API defaults
defaultPref("media.hardware-video-decoding.force-enabled", true);
defaultPref("media.ffmpeg.vaapi.enabled", true);
defaultPref("widget.dmabuf.force-enabled", true);
defaultPref("gfx.webrender.all", true);
defaultPref("layers.acceleration.force-enabled", true);
defaultPref("security.sandbox.gpu.level", 0);
"""

    const val SUDO_SHIM = """#!/bin/bash
# PRoot Rice Compatibility Shim for sudo
# In unrooted PRoot (-0), executes arguments directly without PAM authentication.
while [ ${'$'}# -gt 0 ]; do
    case "${'$'}1" in
        -u|-g|-C|-D|-h|-p|-r|-t|-T|-U)
            shift 2
            ;;
        -E|-b|-e|-H|-k|-K|-n|-S|-s|-v|--)
            shift 1
            ;;
        -*)
            shift 1
            ;;
        *)
            break
            ;;
    esac
done

if [ ${'$'}# -eq 0 ]; then
    exit 0
fi

# Guest applications render on the Adreno 825 through Turnip + Zink (Kopper).
# The compositor itself stays on kms_swrast (GBM EGL init fails with zink on the
# PRoot virtual DRM node), so the accelerated path is applied per application.
export VK_ICD_FILENAMES="${'$'}{VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/freedreno_icd.aarch64.json}"
export VK_DRIVER_FILES="${'$'}{VK_DRIVER_FILES:-${'$'}VK_ICD_FILENAMES}"
export MESA_LOADER_DRIVER_OVERRIDE=zink
export GALLIUM_DRIVER=zink
export LIBGL_ALWAYS_SOFTWARE=0
export TU_DEBUG="${'$'}{TU_DEBUG:-noconform,noubwc}"
export MESA_VK_WSI_PRESENT_MODE="${'$'}{MESA_VK_WSI_PRESENT_MODE:-immediate}"
export MESA_GL_VERSION_OVERRIDE="${'$'}{MESA_GL_VERSION_OVERRIDE:-4.6}"

exec "${'$'}@"
"""

    /**
     * Materializes all shim scripts into the specified directory (e.g. rootfs /usr/local/bin).
     */
    fun installShims(targetDir: File) {
        if (!targetDir.exists()) {
            targetDir.mkdirs()
        }

        val shims = mapOf(
            "startplasma-wayland" to STARTPLASMA_WAYLAND_SHIM,
            "plasma-session-start" to PLASMA_SESSION_START_SHIM,
            "systemctl" to SYSTEMCTL_SHIM,
            "service" to SERVICE_SHIM,
            "loginctl" to LOGINCTL_SHIM,
            "org_kde_powerdevil" to EXIT_ZERO_STUB,
            "upowerd" to EXIT_ZERO_STUB,
            "udisksd" to EXIT_ZERO_STUB,
            "pkexec" to PKEXEC_SHIM,
            "fakeroot" to FAKEROOT_SHIM,
            "makepkg" to MAKEPKG_SHIM,
            "sudo" to SUDO_SHIM,
            "alw-firefox" to FIREFOX_SHIM,
            "firefox" to FIREFOX_SHIM,
            "alw-app-exec" to ALW_APP_EXEC_SHIM,
            "xdg-open" to XDG_OPEN_SHIM,
            "alw-host-query" to ALW_HOST_QUERY_SHIM,
            "alw-gui-run" to ALW_GUI_RUN_SHIM,
            "kitty" to KITTY_SHIM,
            "cliphist" to CLIPHIST_SHIM,
            "brightnessctl" to BRIGHTNESSCTL_SHIM,
            "wpctl" to WPCTL_SHIM,
            "pamixer" to PAMIXER_SHIM,
            "nmcli" to NMCLI_SHIM
        )

        for ((name, content) in shims) {
            val file = File(targetDir, name)
            file.writeText(content)
            try {
                file.setReadable(true, false)
                file.setExecutable(true, false)
            } catch (_: Throwable) {}
        }

        // Chromium / Electron --no-sandbox wrappers (TASK-036)
        for (bin in CHROMIUM_ELECTRON_BINARIES) {
            val file = File(targetDir, bin)
            file.writeText(generateChromiumWrapper(bin))
            try {
                file.setReadable(true, false)
                file.setExecutable(true, false)
            } catch (_: Throwable) {}
        }
    }

    /**
     * Materializes modular environment scripts into /etc/alw/env.d/ and helper sources.
     */
    fun installEnvShims(targetDir: File) {
        if (!targetDir.exists()) {
            targetDir.mkdirs()
        }

        val envShims = mapOf(
            "10-alw-renderer.sh" to RENDERER_ENV_SHIM,
            "20-alw-nosandbox.sh" to NOSANDBOX_ENV_SHIM,
            "30-alw-runtime.sh" to RUNTIME_ENV_SHIM
        )

        for ((name, content) in envShims) {
            val file = File(targetDir, name)
            file.writeText(content)
            try {
                file.setReadable(true, false)
            } catch (_: Throwable) {}
        }

        // Materialize libnosandbox.c in /etc/alw/
        val etcAlwDir = targetDir.parentFile ?: targetDir
        if (!etcAlwDir.exists()) {
            etcAlwDir.mkdirs()
        }
        val nosandboxSrc = File(etcAlwDir, "libnosandbox.c")
        nosandboxSrc.writeText(LIBNOSANDBOX_C)
        try {
            nosandboxSrc.setReadable(true, false)
        } catch (_: Throwable) {}
    }

    /**
     * TASK-054 round 7: materialize the system-wide, upgrade-safe Firefox
     * VA-API fix into the guest rootfs (idempotent; invoked by both runners
     * on every session start and by the provisioning script):
     *
     *  - `usr/local/bin/alw-wrap-firefox-gfxtest`        wrapper installer
     *  - `etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook` PostTransaction hook
     *  - `usr/lib/firefox/defaults/pref/alw-autoconfig.js` + `usr/lib/firefox/alw-vaapi.cfg`
     *
     * Afterwards the gfxtest wrap is applied immediately when Firefox is
     * already installed (host-side mirror of the helper script — see
     * [applyGfxtestWrapIfPristineElf]), so an existing Firefox does not have
     * to wait for its next pacman transaction to pick up the patch.
     */
    fun installFirefoxVaApiSystemFixes(rootfsDir: File) {
        val helper = File(rootfsDir, "usr/local/bin/alw-wrap-firefox-gfxtest")
        helper.parentFile?.mkdirs()
        helper.writeText(ALW_WRAP_FIREFOX_GFXTEST)
        try {
            helper.setReadable(true, false)
            helper.setExecutable(true, false)
        } catch (_: Throwable) {}

        val hook = File(rootfsDir, "etc/pacman.d/hooks/95-alw-firefox-gfxtest.hook")
        hook.parentFile?.mkdirs()
        hook.writeText(ALW_FIREFOX_GFXTEST_HOOK)
        try {
            hook.setReadable(true, false)
        } catch (_: Throwable) {}

        val autoconfig = File(rootfsDir, "usr/lib/firefox/defaults/pref/alw-autoconfig.js")
        autoconfig.parentFile?.mkdirs()
        autoconfig.writeText(ALW_FIREFOX_AUTOCONFIG_JS)
        try {
            autoconfig.setReadable(true, false)
        } catch (_: Throwable) {}

        val vaapiCfg = File(rootfsDir, "usr/lib/firefox/alw-vaapi.cfg")
        vaapiCfg.parentFile?.mkdirs()
        vaapiCfg.writeText(ALW_FIREFOX_VAAPI_CFG)
        try {
            vaapiCfg.setReadable(true, false)
        } catch (_: Throwable) {}

        applyGfxtestWrapIfPristineElf(rootfsDir)
    }

    /**
     * Host-side mirror of /usr/local/bin/alw-wrap-firefox-gfxtest: wraps
     * `usr/lib/firefox/gfxtest` only while it is still the pristine ELF (a
     * fresh pacman install/upgrade restores the ELF; our wrapper is a shell
     * script and is never touched). Idempotent.
     */
    private fun applyGfxtestWrapIfPristineElf(rootfsDir: File) {
        val gfxtest = File(rootfsDir, "usr/lib/firefox/gfxtest")
        if (!gfxtest.isFile) return
        val elfMagic = listOf(0x7F, 'E'.code, 'L'.code, 'F'.code).map { it.toByte() }
        val header = gfxtest.readBytes().take(4)
        if (header != elfMagic) return
        val real = File(rootfsDir, "usr/lib/firefox/gfxtest.real")
        if (!gfxtest.renameTo(real)) return
        val wrapper = File(rootfsDir, "usr/lib/firefox/gfxtest")
        wrapper.writeText(ALW_GFXTEST_WRAPPER)
        try {
            wrapper.setReadable(true, false)
            wrapper.setExecutable(true, false)
        } catch (_: Throwable) {}
    }
}
