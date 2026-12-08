#!/usr/bin/env python3
"""ALW DT_NEEDED normalizer — TASK-050 AC-03.

The staged glibc loader (lib_ld_fast.so) opens a dependent object's DT_NEEDED
entries through its own raw `openat` syscall wrappers, which (a) cannot be
interposed by the libvfs_preload LD_PRELOAD hooks and (b) resolve an absolute
DT_NEEDED name literally against the *Android* root, not the guest profile
root. Arch packages that record an absolute path instead of a bare SONAME --
e.g. `libmpv.so.2` -> `NEEDED /usr/lib/libmujs.so`, `nvim` ->
`NEEDED /usr/lib/lua/5.1/lpeg.so` -- therefore fail with
`cannot open shared object file` under LD_FAST, both when exec'd and (worse)
when dlopen'd, because dlopen never passes through the exec router.

This normalizer rewrites such absolute DT_NEEDED strings in place to the bare
SONAME of the real target (falling back to the basename). A bare name is
strictly shorter than the absolute path it replaces, so the rewrite is a
same-size, offset-preserving overwrite of the .dynstr slot (original string +
NUL, padded with NULs) -- no ELF structure, section table, or file size
changes. The loader then resolves the bare name through `--library-path`
(which already carries $ROOT/usr/lib etc.). When the real target lives in a
non-searched directory (e.g. /usr/lib/lua/5.1), a compatibility symlink is
dropped into /usr/lib so the bare name resolves.

Idempotent: an entry that is already a bare name (no leading '/') is skipped,
so re-running is a no-op. A per-file (mtime, size) state cache under
/var/lib/alw-dt-needed-state keeps repeat passes at ~1 s instead of re-reading
every ELF; files with unresolvable targets are never cached. Kill switch:
ALW_ABSOLUTE_DT_NEEDED=0 disables all modification (restores the un-normalized
behaviour). Dry run: --dry-run reports planned changes without writing.
"""

import os
import struct
import sys

# ---------------------------------------------------------------------------
# ELF64 (little-endian / aarch64) parsing helpers
# ---------------------------------------------------------------------------

PT_LOAD = 1
PT_DYNAMIC = 2
DT_NULL = 0
DT_NEEDED = 1
DT_STRTAB = 5
DT_SONAME = 14

# ELF64 header fields that follow the 16-byte e_ident.
EhdrTail = struct.Struct("<HHIQQQIHHHHHH")
Phdr64 = struct.Struct("<IIQQQQQQ")   # type flags offset vaddr paddr filesz memsz align
Dyn64 = struct.Struct("<qQ")          # tag val


class Elf64:
    """Parses an ELF64-LE image held in a mutable `bytearray` and can rewrite
    DT_NEEDED .dynstr slots in place (same size)."""

    def __init__(self, buf: bytearray):
        if len(buf) < 64 or bytes(buf[:4]) != b"\x7fELF":
            raise ValueError("not an ELF")
        if buf[4] != 2:
            raise ValueError("not ELF64")
        if buf[5] != 1:
            raise ValueError("not little-endian")
        self.buf = buf
        (self.e_type, self.e_machine, self.e_version, self.e_entry,
         self.e_phoff, self.e_shoff, self.e_flags, self.e_ehsize,
         self.e_phentsize, self.e_phnum, self.e_shentsize, self.e_shnum,
         self.e_shstrndx) = EhdrTail.unpack_from(buf, 16)
        self._phdrs = []
        for i in range(self.e_phnum):
            off = self.e_phoff + i * self.e_phentsize
            if off + Phdr64.size > len(buf):
                break
            self._phdrs.append(Phdr64.unpack_from(buf, off))
        self._dyn_off = None
        self._strtab_off = None
        self._needed = []
        self._soname_off = None
        self._parse_dynamic()

    def _parse_dynamic(self):
        buf = self.buf
        for p in self._phdrs:
            if p[0] == PT_DYNAMIC:
                self._dyn_off = p[2]
                break
        if self._dyn_off is None:
            return
        strtab_vaddr = None
        entries = []
        pos = self._dyn_off
        while pos + Dyn64.size <= len(buf):
            tag, val = Dyn64.unpack_from(buf, pos)
            entries.append((tag, val))
            if tag == DT_STRTAB:
                strtab_vaddr = val
            if tag == DT_NULL:
                break
            pos += Dyn64.size
        if strtab_vaddr is None:
            return
        for p in self._phdrs:
            p_type, _flags, p_offset, p_vaddr, _paddr, p_filesz = p[0], p[1], p[2], p[3], p[4], p[5]
            if p_type == PT_LOAD and p_vaddr <= strtab_vaddr < p_vaddr + p_filesz:
                self._strtab_off = strtab_vaddr - (p_vaddr - p_offset)
                break
        if self._strtab_off is None:
            return
        for tag, val in entries:
            if tag == DT_NEEDED:
                self._needed.append(val)
            elif tag == DT_SONAME:
                self._soname_off = val

    def _cstr(self, off):
        buf = self.buf
        try:
            end = buf.index(b"\x00", off)
        except ValueError:
            return b""
        return bytes(buf[off:end])

    def needed_strings(self):
        if self._strtab_off is None:
            return []
        base = self._strtab_off
        return [(o, self._cstr(base + o)) for o in self._needed]

    def soname(self):
        if self._strtab_off is None or self._soname_off is None:
            return None
        return self._cstr(self._strtab_off + self._soname_off)

    def rewrite_needed(self, strtab_off, new_bytes: bytes) -> int:
        """Overwrite the .dynstr slot at `strtab_off` with `new_bytes`, padded
        with NULs to the original slot size (must fit). Returns bytes written
        or 0 if it would not fit. Mutates self.buf in place (same length)."""
        if self._strtab_off is None:
            return 0
        slot = self._strtab_off + strtab_off
        buf = self.buf
        try:
            end = buf.index(b"\x00", slot)
        except ValueError:
            return 0
        orig_len = end - slot + 1
        if len(new_bytes) + 1 > orig_len:
            return 0
        repl = new_bytes + b"\x00" * (orig_len - len(new_bytes))
        buf[slot:slot + orig_len] = repl
        return len(repl)


def _read_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


def soname_of_target(target_path):
    data = _read_elf(target_path)
    if not data:
        return None
    try:
        s = Elf64(bytearray(data)).soname()
        return s.decode() if s else None
    except (ValueError, struct.error, IndexError):
        return None


# ---------------------------------------------------------------------------
# Normalization
# ---------------------------------------------------------------------------

SEARCH_DIRS = ["/usr/lib", "/usr/lib64", "/lib", "/lib64"]

# TASK-050 AC-03: per-file scan cache. A full pass reads every ELF in the
# scanned roots (~13 s on the Pad 8); the hook fires after EVERY pacman
# transaction, so unchanged files must not be re-read. Cache key = path,
# value = (mtime_ns, size) observed after the last successful scan. A file
# is cached only when it is fully resolved (no absolute DT_NEEDED left, or
# all rewritten); files with unresolvable targets are deliberately NOT
# cached so a later package install can fix them. Corrupt/missing state =
# full rescan.
STATE_PATH = "/var/lib/alw-dt-needed-state"


def _stat_key(st):
    ns = getattr(st, "st_mtime_ns", 0) or int(st.st_mtime * 1000000000)
    return "%d.%09d\t%d" % (ns // 1000000000, ns % 1000000000, st.st_size)


def load_state():
    state = {}
    try:
        with open(STATE_PATH, "r") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) == 3:
                    state[parts[0]] = parts[1] + "\t" + parts[2]
    except OSError:
        return {}
    return state


def save_state(state):
    tmp = STATE_PATH + ".tmp"
    try:
        with open(tmp, "w") as f:
            for path in sorted(state):
                f.write(path + "\t" + state[path] + "\n")
        os.replace(tmp, STATE_PATH)
    except OSError:
        try:
            os.unlink(tmp)
        except OSError:
            pass


def is_searched(name):
    for d in SEARCH_DIRS:
        if os.path.exists(os.path.join(d, name)):
            return True
    return False


def ensure_resolvable(bare, target, dry, stats):
    """If bare `bare` is not in a searched dir but `target` lives under
    /usr/lib, drop a compatibility symlink /usr/lib/<bare> -> <rel target>."""
    if is_searched(bare):
        return True
    if not target.startswith("/usr/lib/"):
        return False
    link = os.path.join("/usr/lib", bare)
    if os.path.islink(link) or os.path.exists(link):
        return True
    rel = os.path.relpath(target, "/usr/lib")
    if dry:
        stats["symlinks"].append((link, rel))
        return True
    try:
        os.symlink(rel, link)
        stats["symlinks"].append((link, rel))
        return True
    except OSError:
        return False


def stat_is_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def normalize_file(path, dry, stats):
    """Normalize one ELF. Returns True when the file is fully resolved and
    may be cached, False when a missing absolute-NEEDED target leaves room
    for a later package install to fix it (do not cache in that case)."""
    data = _read_elf(path)
    if not data or data[:4] != b"\x7fELF" or data[4] != 2:
        return True
    try:
        e = Elf64(bytearray(data))
    except (ValueError, struct.error, IndexError):
        return True
    needed = e.needed_strings()
    if not needed:
        return True
    targets = [(off, s) for off, s in needed if s.startswith(b"/")]
    if not targets:
        return True
    cacheable = True
    for strtab_off, s in targets:
        orig = s.decode("utf-8", "replace")
        if not os.path.exists(orig):
            stats["skipped_missing_target"] += 1
            cacheable = False
            continue
        bare = (soname_of_target(orig) or os.path.basename(orig)).encode()
        if len(bare) >= len(s):
            stats["skipped_too_long"] += 1
            continue
        if not ensure_resolvable(bare.decode(), orig, dry, stats):
            stats["skipped_unresolvable"] += 1
            continue
        if dry:
            stats["planned"].append((path, orig, bare.decode()))
            continue
        if e.rewrite_needed(strtab_off, bare) == 0:
            stats["skipped_too_long"] += 1
            continue
        stats["fixed"].append((path, orig, bare.decode()))
        stats["_dirty"].add(path)
    # write back only if something changed and not dry
    if not dry and path in stats["_dirty"]:
        stats["_dirty"].discard(path)
        try:
            with open(path, "r+b") as f:
                f.seek(0)
                f.write(bytes(e.buf))
            stats["rewritten"].append(path)
        except OSError:
            # Fallback: temp file + atomic rename. Resolve symlinks so we
            # replace the real file, never the symlink itself.
            real = os.path.realpath(path)
            tmp = real + ".alw-dttmp"
            try:
                with open(tmp, "wb") as f:
                    f.write(bytes(e.buf))
                os.chmod(tmp, os.stat(real).st_mode & 0o7777)
                os.replace(tmp, real)
                stats["rewritten"].append(path)
            except OSError:
                stats["failed"].append(path)
                cacheable = False  # unwritten: keep retrying on later runs
                try:
                    os.unlink(tmp)
                except OSError:
                    pass
    return cacheable


def scan_roots(roots, dry, stats):
    seen = set()
    state = stats["state"]
    for root in roots:
        if not os.path.isdir(root):
            continue
        for dirpath, _dirs, files in os.walk(root):
            for fn in files:
                p = os.path.join(dirpath, fn)
                try:
                    st = os.stat(p)
                except OSError:
                    continue
                stats["live"].add(p)
                key = (st.st_dev, st.st_ino)
                if key in seen:
                    continue
                seen.add(key)
                skey = _stat_key(st)
                if state.get(p) == skey:
                    stats["cached"] += 1
                    continue
                if not stat_is_elf(p):
                    # Cache the negative decision too: the open() behind
                    # stat_is_elf on ~28k non-ELF files is the residual cost.
                    if not dry:
                        state[p] = skey
                    continue
                if normalize_file(p, dry, stats):
                    if not dry:
                        try:
                            st = os.stat(p)  # post-write mtime/size
                        except OSError:
                            pass
                        state[p] = _stat_key(st)


def main():
    dry = "--dry-run" in sys.argv
    if os.environ.get("ALW_ABSOLUTE_DT_NEEDED") == "0":
        print("[fix-dt-needed] disabled by ALW_ABSOLUTE_DT_NEEDED=0")
        return 0
    roots = ["/usr/lib", "/usr/lib64", "/usr/bin", "/usr/sbin", "/usr/libexec"]
    stats = {
        "planned": [], "fixed": [], "rewritten": [], "failed": [],
        "symlinks": [], "_dirty": set(), "live": set(), "cached": 0,
        "state": load_state(),
        "skipped_missing_target": 0, "skipped_too_long": 0,
        "skipped_unresolvable": 0,
    }
    scan_roots(roots, dry, stats)
    if not dry:
        # Prune state for paths that vanished since the last pass, then persist.
        for p in list(stats["state"]):
            if p not in stats["live"]:
                del stats["state"][p]
        save_state(stats["state"])
    mode = "DRY-RUN" if dry else "APPLY"
    n = len(stats["planned"]) + len(stats["fixed"])
    print(f"[fix-dt-needed] {mode}: roots={roots}")
    for p, o, b in stats["planned"] + stats["fixed"]:
        print(f"[fix-dt-needed]   {p}: {o} -> {b}")
    for link, rel in stats["symlinks"]:
        print(f"[fix-dt-needed]   symlink {link} -> {rel}")
    print(f"[fix-dt-needed] {mode}: changes={n} rewritten={len(stats['rewritten'])} "
          f"cached={stats['cached']} "
          f"failed={len(stats['failed'])} skip(missing)={stats['skipped_missing_target']} "
          f"skip(too_long)={stats['skipped_too_long']} "
          f"skip(unresolvable)={stats['skipped_unresolvable']}")
    return 1 if stats["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())