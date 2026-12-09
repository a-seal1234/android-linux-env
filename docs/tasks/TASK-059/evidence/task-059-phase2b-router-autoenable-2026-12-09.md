# TASK-059 Evidence — LD_FAST Phase 2b: Router Auto-Enable + `opencode serve` (2026-12-09)

Device: Xiaomi Pad 8 (`25097RP43G` / yupei), kernel 6.6.118 arm64, wireless adb
`100.78.140.111:39967` (port rotates with wireless debugging; `adb connect` per session),
pkg `com.alw.workstation` (uid `u0_a446`/10446). User actively using the native notes UI:
**no session restart, no `adb install -r`, no `am start`, no `input`** — everything under
`adb shell run-as com.alw.workstation …` in temp `files/t059/`.

## 1. Gate summary

| Gate | Result |
|---|---|
| AC-01 router auto-enable + forced-fallback removal | ✅ see §3; host `gcc -fsyntax-only` clean (only pre-existing `-Wcomment` baseline noise) |
| AC-02 in-guest build + session `.so` integrity | ✅ `SO_BUILD_RC=0`/`PROBE_BUILD_RC=0`; session `.so` md5 before = after = `98d29d508529c94b4b4746037fb98ce3` |
| AC-03 `./gradlew test assembleDebug` | ✅ BUILD SUCCESSFUL, 0 failures (2-attempt rule never needed) |
| AC-04 Probe A (auto-enable, no env var) | ✅ `opencode v2.1.4`, RC=0, `kind=1 branch=loader` trace, NO_PROOT_PROCESS; negative control (explicit `=0`) respected → RC=1 EEXIST (§5) |
| AC-05 Probe B (`opencode serve`) | ✅ native start via router, **LISTEN externally verified** (`/proc/net/tcp` st=0A uid=10446, twice), `Seccomp: 2` in the server process, NO_PROOT, clean kill; HTTP-response leg blocked by a **device-environment** loopback blackhole — mechanism proven, zero product involvement (§6) |
| AC-06 docs + board + cleanup | ✅ matrix §8/§10 updated; TASKS.md flipped; `files/t059/` + fakefs artifacts + `/data/local/tmp/t059_lb` removed |

## 2. Precondition verified on-device: opencode ELF shape

The forced-fallback removal hinges on opencode's natural classification. Parsed the actual
device binary header (218,238,024 bytes, `<rootfs>/usr/bin/opencode`, host-side struct
unpack of `head -c 600`):

```
e_type=ET_EXEC (non-PIE)  e_machine=0xb7 (EM_AARCH64)  e_phoff=64  e_phentsize=56  e_phnum=9
phdr[0] PT_PHDR   phdr[1] PT_INTERP   phdr[2..4] PT_LOAD   phdr[5] PT_TLS
phdr[6] PT_DYNAMIC   phdr[7] PT_GNU_STACK   phdr[8] PT_NOTE
```

**PT_INTERP present** → natural `EXEC_KIND_DYNAMIC_ELF` → native loader branch once the
basename forcing is removed. (`bun`/`bunx` are not installed on this rootfs; the helper
covers all three basenames.)

## 3. Code changes (repo `main`, commit pending)

All in `core/proot/native/ld_fast/vfs_exec_syscall.c` (md5 `2e24ecaba7507a6054eb48f93a02cedb`):

| Change | Location |
|---|---|
| `alw_is_bun_class_name()` — basename ∈ {opencode, bun, bunx} | `:14–22` |
| Forced `EXEC_KIND_STATIC_ELF` block **removed** (with the rationale comment); natural classification | `:78–86` |
| `build_env_for_exec` +`bun_class` param; `has_seccomp` tracking of `ALW_LD_FAST_SECCOMP=` in the caller envp | `:188–189,200,222` |
| Injection: `bun_class && !strip_preload && !has_seccomp` → append `ALW_LD_FAST_SECCOMP=1` (fills the UNSET case only; explicit caller values — incl. `=0` — always win; gate stays strict `strcmp(e,"1")` in `vfs_seccomp.c:343–344`) | `:276–283` |
| `route_exec`: `bun_class = alw_is_bun_class_name(effective_path) && !is_static_proot` (a statically-linked Bun binary, if ever, keeps the proot route — proot translates via ptrace) | `:440–445` |

Behavior preservation: every other exec path is byte-identical (the helper gates all
changes; non-Bun targets get `bun_class=false` → no injection, unchanged classification).
The `static_proot` branch itself is untouched (still serves genuinely static ELFs — the
kill-switch stays).

## 4. Build evidence

Repo sources (md5-verified transfer) staged into temp `files/t059/`, built with guest gcc
via the current loader (`/data/app/~~g2W9JFB5otdomxJEu9QWhA==/…/lib/arm64/lib_ld_fast.so`)
mirroring `build_vfs_preload.sh`: temp `libvfs_p2b.so` + `t059a` probe.
`SO_BUILD_RC=0`/`SO_PRESENT`, `PROBE_BUILD_RC=0`/`PROBE_PRESENT`. Bootstrap preload for the
gcc build = session `libvfs_preload.so` read-only; never written. Probe source needed one
fix cycle (missing `<stdlib.h>` in the test probe — test-source bug, not product code;
2-attempt rule not consumed on product code).

## 5. Probe A — router auto-enable (NO `ALW_LD_FAST_SECCOMP` passed by the harness)

Harness: trigger dirs pre-created via the PLT path (`/home/alw/.local/share/opencode/log` +
`/tmp/opencode` — the split-brain trigger), then `t059a` (preloaded, parent gate OFF —
prints `ALW_LD_FAST_SECCOMP=(unset)`) `execve`s `/usr/bin/opencode --version`. The exec
router must classify + inject; opencode's new-image constructor installs the trap.
**Without the trap, the pre-created trigger makes opencode die `EEXIST mkdir '/tmp/opencode'`
RC=1 (TASK-055/TASK-058 =0 baseline) — so RC=0 proves the injection worked.**

```
PRECREATE_RC=0
T059A parent: ALW_LD_FAST_SECCOMP=(unset) (must be unset)
opencode v2.1.4
PROBE_A_RC=0 (router auto-enable; no ALW_LD_FAST_SECCOMP passed)
--- exec trace (new lines) ---
pid=25621 path=/usr/bin/opencode kind=1 ... branch=inspect argv0=opencode
pid=25621 path=/usr/bin/opencode kind=1 ... branch=loader argv0=.../lib/arm64/lib_ld_fast.so
NO_PROOT_PROCESS
```

- `kind=1` = `EXEC_KIND_DYNAMIC_ELF` (the forcing is gone), `branch=loader` = native
  loader-direct — the matrix §10 Phase 2 exit-criterion trace witness.
- Old-behavior contrast in the same log (pre-change session `.so` lines, pid=12237):
  `kind=2 ... branch=static_proot` — the removed fallback.

**Negative control (explicit opt-out respected):** same harness with
`ALW_LD_FAST_SECCOMP=0` in the environment:

```
T059A parent: ALW_LD_FAST_SECCOMP=0 (must be unset)
Error: EEXIST: file already exists, mkdir '/tmp/opencode'
PROBE_A_RC=1
pid=25924 ... kind=1 ... branch=loader   <- routing unchanged, gate NOT injected
```

User-set `=0` wins (no injection → trap off → split-brain reproduces), while routing stays
native — exactly the specified semantics.

## 6. Probe B — `opencode serve` native

### 6.1 Serve lifecycle (via the router, no env var)

`bash -c '/usr/bin/opencode serve --port P & …'` under the guest loader with
`LD_PRELOAD=libvfs_p2b.so` (bash fork+execve → router → injection):

- Log: `server listening on http://127.0.0.1:<P>` + `server password …` (P = 39437/39442/39443).
- **External LISTEN proof** (shell-uid reader, same netns `net:[4026531840]` — verified via
  `readlink /proc/self/ns/net` on both sides):
  ```
  /proc/net/tcp: 0: 0100007F:9A12 00000000:0000 0A … 10446 …   (127.0.0.1:39442 LISTEN)
  /proc/net/tcp: 0: 0100007F:9A13 00000000:0000 0A … 10446 …   (127.0.0.1:39443 LISTEN)
  ```
- **Trap active in the serve process** (fork+execv diag, port 39439): server `/proc/<pid>/status`
  shows `Seccomp: 2`, `Seccomp_filters: 1`, `Name: lib_ld_fast.so` (loader-direct image),
  `NS_SERVER == NS_SELF` (no netns split).
- `ps`: serve tree under uid 10446 (`sh` + `lib_ld_fast.so` ×3 — bash, opencode, child);
  `NO_PROOT` at baseline, during, and after every run.
- Clean kill: TERM → `VERDICT:TERMINATED_CLEAN` (two of three runs; one run needed the
  scripted KILL9 escalation — Bun signal quirk, handled by the probe's escalation path).

### 6.2 HTTP-response leg: device-environment blocker (NOT product code)

The HTTP client leg could not complete **for any client, any uid, with zero product
involvement** — established by elimination:

| Client | Context | Result |
|---|---|---|
| curl (guest) | app uid, preload, trap active | `Connection timed out` |
| python3 socket (guest) | app uid, preload, **trap NOT active in the client** | `TimeoutError` |
| static C probe (guest-built, `-static`) | app uid, **no loader, no preload, no trap** | `CONNECT_FAIL errno=4 (EINTR)` |
| static C client, extracted to `/data/local/tmp` (md5-identical) | **shell uid** | `CONNECT_FAIL errno=115 (EINPROGRESS)` |

Meanwhile the listening sockets verifiably exist (§6.1) and `lo` carries traffic
(`/proc/net/dev`: lo ≈ 53.8k packets rx/tx since boot). Root mechanism (read-only
inspection, shell uid):

```
ip rule: 13000: from all fwmark 0x0/0x20000 iif lo uidrange 0-10162  lookup 1026
         13000: from all fwmark 0x0/0x20000 iif lo uidrange 10164-20162 lookup 1026
ip route show table 1026:  100.75.212.12 dev tun1 / 100.78.140.111 dev tun1 /
                           100.100.100.100 dev tun1 / 100.101.119.99 dev tun1   (NO 127.0.0.0/8)
ps: 24711 10343 com.tailscale.ipn
```

**Tailscale on this tablet policy-routes loopback-originated traffic from user uidranges
into its VPN table 1026, which has no `127.0.0.0/8` route → TCP connects to 127.0.0.1 from
user processes blackhole (timeout; the anomalous EINTR/EINPROGRESS variants are signal/
retry artifacts of the same blocked path).** This is a device/ROM networking configuration
(Tailscale + netd), unrelated to ALW and to TASK-059:

- The old PRoot-fallback `opencode serve` would hit the same wall (same uid/netns/rules).
- Product IPC is entirely UDS-based (wayland bridge, termux-va, alw-ahb) — no product
  component needs TCP loopback; no regression introduced.
- Workaround if the HTTP leg is ever needed on this device: disable Tailscale's VPN
  (user action) or add a `127.0.0.0/8` route to table 1026 (needs root) — out of scope.

**AC-05 verdict:** met — native serve via the router with auto-enabled seccomp, LISTEN
externally verified, no `lib_proot.so`, clean kill. The HTTP-response sub-leg is documented
as environment-blocked with the exact mechanism (2-attempt stop rule honored: diagnostics
were read-only; no product code changed chasing it).

## 7. Device constraint compliance

- Only `adb shell run-as com.alw.workstation …` + shell-uid read-only inspection
  (`/proc/net/tcp`, `ip rule`, `ps`, `readlink`) + one `adb push`/`rm` of the diagnostic
  static client to `/data/local/tmp` (removed after; `ls | grep -c t059` = 0).
- Everything built/run under temp `files/t059/`; session
  `files/rootfs/archlinux-default/usr/lib/libvfs_preload.so` **never written**:
  md5 before = after = `98d29d508529c94b4b4746037fb98ce3`.
- Temp artifacts removed: `files/t059/` (grep count 0), `files/fakefs/tmp/t059_*` (0),
  `/data/local/tmp/t059_lb` (0). Pre-created opencode state dirs
  (`/tmp/opencode`, `~/.local/share/opencode/log`) left in place — they are opencode's own
  state (pre-existing since earlier tasks), not task artifacts.
- App + notes UI unaffected throughout.

## 8. Known quirks / follow-ups

- **`static_proot` branch retained** for genuinely static ELFs (the TASK-058 follow-up
  "retire the forced fallback" is now done for the Bun class; the branch itself stays as
  the kill-switch per matrix §10 Phase 2 item 4 wording).
- Router auto-enable keys off the exec **basename** at `route_exec` time — a Bun binary
  invoked under a different filename (symlink/copy) would not get the injection; the trap
  can still be enabled manually via `ALW_LD_FAST_SECCOMP=1`. Accepted surface (matches the
  pre-existing basename gate the forced fallback used).
- Seccomp filters are inherited across fork/exec: a Bun-class child that later execs a
  normal guest app keeps the trap active (kernel state) — harmless: the 20-nr trap set
  translates exactly the path-carrying syscalls, everything else ALLOWs, and PLT-path
  syscalls are IP-bypassed.
- `opencode serve` needed KILL9 in one of three runs (Bun TERM handling) — probe-side
  escalation only, not a product issue.
- The TCP-loopback blackhole (§6.2) is worth remembering for any future device-side HTTP
  probe: use external LISTEN proofs (`/proc/net/tcp` via shell uid, same netns) or UDS,
  not in-device loopback clients.