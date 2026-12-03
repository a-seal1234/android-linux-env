#!/usr/bin/env bash
set -euo pipefail

# Standalone ld_fast profile launcher (zero regression to existing proot backend).
# Usage:
#   ./ld_fast_launch.sh <PROFILE_ROOT> [FAKEFS_ROOT] -- <command> [args...]

if [ "$#" -lt 2 ]; then
    echo "Usage: $0 <PROFILE_ROOT> [FAKEFS_ROOT] -- <command> [args...]" >&2
    exit 1
fi

PROFILE_ROOT="$(cd "$1" && pwd)"
shift

FAKEFS_ROOT=""
if [ "${1:-}" != "--" ]; then
    FAKEFS_ROOT="$(cd "$1" && pwd)"
    shift
fi

if [ "${1:-}" = "--" ]; then
    shift
fi

if [ "$#" -eq 0 ]; then
    set -- /usr/bin/bash -l
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# Note: On Android targetSdk >= 29 (app/build.gradle.kts has targetSdk = 35),
# W^X / SELinux blocks execve() from filesDir; pass ALW_LD_FAST_LD pointing to
# nativeLibraryDir/lib_ld_fast.so on-device.
LD_FAST_DIR="${PROFILE_ROOT}/etc/alw/ld_fast"
PATCHED_LD="${ALW_LD_FAST_LD:-${LD_FAST_DIR}/ld-linux-aarch64.so.1}"
VFS_PRELOAD="${ALW_VFS_PRELOAD:-${PROFILE_ROOT}/usr/lib/libvfs_preload.so}"

if [ -n "${FAKEFS_ROOT}" ]; then
    mkdir -p "${FAKEFS_ROOT}/dev/shm" "${FAKEFS_ROOT}/tmp/rt" "${FAKEFS_ROOT}/var/tmp" "${FAKEFS_ROOT}/run"
    chmod 1777 "${FAKEFS_ROOT}/dev/shm" || true
else
    mkdir -p "${PROFILE_ROOT}/tmp/shm"
    chmod 1777 "${PROFILE_ROOT}/tmp/shm" || true
fi

if [ ! -x "${PATCHED_LD}" ]; then
    mkdir -p "${LD_FAST_DIR}"
    python3 "${SCRIPT_DIR}/patch_ld_linux.py" \
        --profile-root "${PROFILE_ROOT}" \
        --out-ld "${PATCHED_LD}"
fi

if [ ! -f "${VFS_PRELOAD}" ]; then
    echo "[ld_fast] ERROR: libvfs_preload.so not found at ${VFS_PRELOAD}" >&2
    echo "[ld_fast] Run build_vfs_preload.sh first." >&2
    exit 1
fi

TARGET_BIN="$1"
shift

if [[ "${TARGET_BIN}" != /* ]]; then
    for dir in /usr/local/bin /usr/bin /bin; do
        if [ -x "${PROFILE_ROOT}${dir}/${TARGET_BIN}" ]; then
            TARGET_BIN="${dir}/${TARGET_BIN}"
            break
        fi
    done
fi

HOST_TARGET="${PROFILE_ROOT}${TARGET_BIN}"

export ALW_LD_FAST_ROOT="${PROFILE_ROOT}"
export ALW_LD_FAST_FAKEFS="${FAKEFS_ROOT}"
export ALW_LD_FAST_RUNTIME="${FAKEFS_ROOT:+${FAKEFS_ROOT}/tmp/rt}"
export ALW_LD_FAST_LD="${PATCHED_LD}"
export ALW_PROOT_BIN="${ALW_PROOT_BIN:-${ALW_LD_FAST_PROOT:-}}"
export ALW_LD_FAST_EXE="${TARGET_BIN}"

export GLIBC_TUNABLES="glibc.pthread.rseq=0"
export XDG_RUNTIME_DIR="/tmp/rt"
export WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-wayland-0}"
export PULSE_SERVER="${PULSE_SERVER:-unix:/tmp/rt/pulse/native}"
export MOZ_DISABLE_CONTENT_SANDBOX=1
export MOZ_DISABLE_RDD_SANDBOX=1
export MOZ_DISABLE_GMP_SANDBOX=1
export MOZ_ENABLE_WAYLAND=1
export PATH="/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin"
LIB_PATHS="${PROFILE_ROOT}/etc/alw/ld_fast:${PROFILE_ROOT}/usr/lib:${PROFILE_ROOT}/usr/lib/pulseaudio:${PROFILE_ROOT}/usr/lib/libproxy:${PROFILE_ROOT}/lib"
for conf_dir in "${PROFILE_ROOT}/etc/ld.so.conf.d" "${PROFILE_ROOT}/usr/lib/ld.so.conf.d"; do
    if [ -d "${conf_dir}" ]; then
        for cf in "${conf_dir}"/*.conf; do
            [ -f "${cf}" ] || continue
            while IFS= read -r line; do
                line="${line%%#*}"
                line="$(printf '%s' "${line}" | xargs)"
                case "${line}" in
                    /*) [ -d "${PROFILE_ROOT}${line}" ] && LIB_PATHS="${LIB_PATHS}:${PROFILE_ROOT}${line}" ;;
                esac
            done < "${cf}"
        done
    fi
done

export LD_LIBRARY_PATH="${LIB_PATHS}"
export ALW_LD_FAST_LIBPATH="${LIB_PATHS}"
export LD_PRELOAD="${VFS_PRELOAD}${LD_PRELOAD:+:${LD_PRELOAD}}"

exec "${PATCHED_LD}" \
    --library-path "${LIB_PATHS}" \
    --inhibit-cache \
    --argv0 "${TARGET_BIN}" \
    "${HOST_TARGET}" "$@"
