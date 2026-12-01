#!/usr/bin/env python3
"""
Copy and stage ld-linux-aarch64.so.1 for ld_fast without overflowing fixed
ELF .rodata string slots (e.g. /etc/ld.so.cache is only 15 chars + NUL).

For Android targetSdk >= 29 (W^X / SELinux app_data_file), the output linker
should be staged into `nativeLibraryDir` (e.g. lib_ld_fast.so), and invoked
with `--library-path <PROFILE_ROOT>/usr/lib:<PROFILE_ROOT>/lib --inhibit-cache`.
"""

import argparse
import os
import shutil
import sys


def patch_string_in_elf(data: bytearray, old_str: bytes, new_str: bytes) -> int:
    """Replace NUL-terminated ELF strings ONLY when new_str fits in the slot."""
    if len(new_str) > len(old_str):
        return 0
    padded = new_str + b"\x00" * (len(old_str) - len(new_str))
    count = 0
    start = 0
    needle = old_str + b"\x00"
    repl = padded + b"\x00"
    while True:
        idx = data.find(needle, start)
        if idx == -1:
            break
        data[idx : idx + len(repl)] = repl
        count += 1
        start = idx + len(repl)
    return count


def patch_blocked_syscalls(data: bytearray, syscalls=(293, 99)) -> int:
    """Replace `mov x8, #<nr>; ...; svc #0` for syscalls blocked by Android 15/16
    untrusted_app seccomp (__NR_rseq=293, __NR_set_robust_list=99) with
    `mov x0, #-38 (-ENOSYS)` so glibc skips them cleanly without SIGSYS."""
    import struct
    svc = b"\x01\x00\x00\xd4"
    mov_enosys = struct.pack("<I", 0x928004a0)  # mov x0, #-38 (-ENOSYS)
    count = 0
    idx = 0
    while True:
        idx = data.find(svc, idx)
        if idx == -1:
            break
        if idx >= 12 and (idx % 4 == 0):
            for back in range(4, 48, 4):
                if idx < back:
                    break
                insn = struct.unpack_from("<I", data, idx - back)[0]
                if insn == 0xd4000001:  # stop at a prior svc #0
                    break
                if (insn & 0x7fe0001f) == 0x52800008 and ((insn >> 5) & 0xffff) in syscalls:
                    data[idx : idx + 4] = mov_enosys
                    count += 1
                    break
        idx += 4
    return count


def main() -> int:
    parser = argparse.ArgumentParser(description="Stage/patch ld-linux-aarch64.so.1 for ld_fast")
    parser.add_argument("--profile-root", required=True, help="Absolute path to <PROFILE_ROOT>")
    parser.add_argument(
        "--src-ld",
        default=None,
        help="Source ld-linux-aarch64.so.1 (defaults to <PROFILE_ROOT>/usr/lib/ld-linux-aarch64.so.1)",
    )
    parser.add_argument(
        "--out-ld",
        required=True,
        help="Destination path for staged ld-linux-aarch64.so.1 (e.g. jniLibs/arm64-v8a/lib_ld_fast.so)",
    )
    args = parser.parse_args()

    profile_root = os.path.abspath(args.profile_root).rstrip("/")
    src_ld = args.src_ld or os.path.join(profile_root, "usr", "lib", "ld-linux-aarch64.so.1")
    out_ld = os.path.abspath(args.out_ld)

    if not os.path.isfile(src_ld):
        print(f"[patch_ld_linux] ERROR: Source dynamic linker not found: {src_ld}", file=sys.stderr)
        return 1

    os.makedirs(os.path.dirname(out_ld), exist_ok=True)
    if os.path.abspath(src_ld) != out_ld:
        shutil.copy2(src_ld, out_ld)
    os.chmod(out_ld, 0o755)

    with open(out_ld, "rb") as f:
        elf = bytearray(f.read())

    target_cache = f"{profile_root}/etc/ld.so.cache".encode("utf-8")
    target_usr_lib = f"{profile_root}/usr/lib/".encode("utf-8")
    target_lib = f"{profile_root}/lib/".encode("utf-8")

    # Never overflow .rodata slots; if profile_root is longer than the fixed slot,
    # skip in-binary string rewrite and rely on --library-path + --inhibit-cache.
    patched_cache = patch_string_in_elf(elf, b"/etc/ld.so.cache", target_cache)
    patched_usr_lib = patch_string_in_elf(elf, b"/usr/lib/", target_usr_lib)
    patched_lib = patch_string_in_elf(elf, b"/lib/", target_lib)
    patched_rseq = patch_blocked_syscalls(elf, (293, 99))

    if patched_cache or patched_usr_lib or patched_lib or patched_rseq:
        with open(out_ld, "wb") as f:
            f.write(elf)

    print(
        f"[patch_ld_linux] Staged {out_ld}\n"
        f"  profile_root : {profile_root}\n"
        f"  cache_patch  : {patched_cache} (overflow-safe; use --inhibit-cache at runtime)\n"
        f"  usr_lib_patch: {patched_usr_lib} (overflow-safe; use --library-path at runtime)\n"
        f"  lib_patch    : {patched_lib}\n"
        f"  rseq_patch   : {patched_rseq} (replaced __NR_rseq svc #0 with -ENOSYS)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
