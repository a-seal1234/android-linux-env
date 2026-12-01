#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_SO="${1:-${SCRIPT_DIR}/libalw_vfs.so}"

gcc -shared -fPIC -O2 -Wall -Wextra \
    "${SCRIPT_DIR}/libalw_vfs.c" \
    -o "${OUT_SO}" \
    -ldl -lpthread

echo "[alw_vfs] built ${OUT_SO}"
