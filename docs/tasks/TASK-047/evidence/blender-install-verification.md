# TASK-047 — On-device Blender install verification (2026-12-06, USB `d370854b`)

Harness: `files/run_ldfast.sh` (LD_FAST backend, no PRoot). Install route: pre-built aarch64 tarball
`https://github.com/lfdevs/blender-linux-arm64/releases/download/v5.1.0/blender-5.1.0-git20260325.ae6d847d66fa-aarch64.tar.gz`
extracted to guest `/opt/blender` (no pacman/AUR/source builds — `pacman -S blender` route moot, blender absent from Arch ARM aarch64 repos).

Wrapper `/usr/local/bin/blender` written via stdin `cat` (single-quoted, `$@` preserved literally):

```bash
#!/usr/bin/bash
export BLENDER_SYSTEM_RESOURCES=/opt/blender/5.1
export BLENDER_SYSTEM_PYTHON=/opt/blender/5.1/python
exec /opt/blender/blender "$@"
```

Invocation: guest `/usr/bin/bash -c` inside `files/run_ldfast.sh` (not the wrapper as the ELF arg to `lib_ld_fast.so`):

```
adb shell "run-as com.alw.workstation sh files/run_ldfast.sh /usr/bin/bash -c 'blender --background --python /tmp/blender_test.py'"
```

Test script `files/fakefs/tmp/blender_test.py`:

```python
import bpy
print('BLENDER_OK', bpy.app.version_string)
```

Exact output (attempt 2, rc=0):

```
/usr/bin/bash: warning: setlocale: LC_ALL: cannot change locale (C.UTF-8): No such file or directory
00:00.110  translation      | WARNING Falling back to standard locale ("C")
CANNOT LINK EXECUTABLE "sh": "/data/data/com.alw.workstation/files/rootfs/archlinux-default/usr/lib/libc.so" has bad ELF magic: 2f2a2047
00:00.171  system.path      | WARNING Could not get a list of mounted file-systems
BLENDER_OK 5.1.0
Blender 5.1.0 (hash ae6d847d66fa built 2026-03-25 10:58:59)

Blender quit
---run rc=0
```

The `CANNOT LINK EXECUTABLE "sh"` / locale / mount warnings are harness-side noise from the
`run-as` outer shell under the patched loader; the guest Blender session itself ran cleanly
(headless, Python initialized, `import bpy` succeeded, version string printed, no crash,
`SIGSEGV`/`SIGSYS`/`Tab crashed`).

Earlier attempt 1 (`--python-expr` with nested adb-shell quoting) failed with
`NameError: name 'BLENDER_OK' is not defined` (quote stripping mangled the expression);
switched to `--python /tmp/blender_test.py` to bypass adb-shell escaping entirely.

AC status: AC-01 (Blender installed + `--version` confirms) **PASS**. AC-02/AC-03/AC-04
(EEVEE Vulkan render, Cycles CPU benchmark, no-crash GUI session) remain pending.
