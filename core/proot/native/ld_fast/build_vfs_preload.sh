#!/usr/bin/env bash
set -euo pipefail

# Build libvfs_preload.so targeting aarch64-unknown-linux-gnu (glibc ABI).
# Usage:
#   ./build_vfs_preload.sh [output_so] [optional_sysroot]

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="${SCRIPT_DIR}/libvfs_preload.c"
OUT="${1:-${SCRIPT_DIR}/libvfs_preload.so}"
SYSROOT="${2:-${ALW_AARCH64_SYSROOT:-}}"

CFLAGS=(-O2 -Wall -Wextra -fPIC -shared -D_GNU_SOURCE)
LDFLAGS=(-ldl -lpthread)

if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    echo "[ld_fast] Building with aarch64-linux-gnu-gcc -> ${OUT}"
    aarch64-linux-gnu-gcc "${CFLAGS[@]}" "${SRC}" -o "${OUT}" "${LDFLAGS[@]}"
elif [ "$(uname -m)" = "aarch64" ] && command -v gcc >/dev/null 2>&1; then
    echo "[ld_fast] Building natively on aarch64 with gcc -> ${OUT}"
    gcc "${CFLAGS[@]}" "${SRC}" -o "${OUT}" "${LDFLAGS[@]}"
elif command -v clang >/dev/null 2>&1 && [ -n "${SYSROOT}" ] && [ -d "${SYSROOT}/usr/include" ]; then
    echo "[ld_fast] Building with clang --target=aarch64-unknown-linux-gnu --sysroot=${SYSROOT} -> ${OUT}"
    clang --target=aarch64-unknown-linux-gnu --sysroot="${SYSROOT}" \
        "${CFLAGS[@]}" "${SRC}" -o "${OUT}" "${LDFLAGS[@]}"
else
    cat >&2 <<EOF
[ld_fast] ERROR: No aarch64-unknown-linux-gnu C toolchain found on host.
Options:
  1. Install aarch64-linux-gnu-gcc on host, OR
  2. Pass an extracted Arch ARM rootfs as sysroot:
     $0 ${OUT} /path/to/rootfs/arch-aarch64
  3. Build directly inside the guest rootfs on-device:
     gcc -O2 -fPIC -shared libvfs_preload.c -o libvfs_preload.so -ldl -lpthread
EOF
    exit 1
fi

ls -lh "${OUT}"
