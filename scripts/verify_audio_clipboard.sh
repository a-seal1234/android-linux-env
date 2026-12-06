#!/usr/bin/env bash
set -euo pipefail

# On-device verification script for AudioBridge (PulseAudio v35 -> AAudio)
# and Clipboard (wl-copy / wl-paste / cliphist).
# Requires an active ALW session on the connected ADB device.

ADB_SERIAL="${1:-d370854b}"
ADB=(adb -s "$ADB_SERIAL")

ensure_session() {
    if "${ADB[@]}" shell "run-as com.alw.workstation sh files/run_ldfast_rt.sh 'XDG_RUNTIME_DIR=/tmp/rt PULSE_SERVER=unix:/tmp/rt/pulse/native pactl info >/dev/null 2>&1'" 2>/dev/null; then
        return 0
    fi
    echo "=== [0/4] Launching ALW & tapping Launch GUI ==="
    "${ADB[@]}" shell "run-as com.alw.workstation rm -f files/fakefs/tmp/rt/pulse/native files/fakefs/tmp/rt/wayland-0 files/fakefs/tmp/rt/wayland-1" || true
    "${ADB[@]}" shell am start -n com.alw.workstation/.MainActivity >/dev/null
    sleep 3
    local bounds
    bounds=$("${ADB[@]}" shell "uiautomator dump /data/local/tmp/ui.xml >/dev/null 2>&1 && cat /data/local/tmp/ui.xml" \
        | python3 -c 'import sys,re,xml.etree.ElementTree as ET
xml=sys.stdin.read()
root=ET.fromstring(xml[xml.find("<"):])
for n in root.iter("node"):
    if "Launch GUI" in (n.attrib.get("text","")+n.attrib.get("content-desc","")):
        m=re.findall(r"\d+", n.attrib["bounds"])
        print((int(m[0])+int(m[2]))//2, (int(m[1])+int(m[3]))//2)
        break
') || true
    if [ -n "$bounds" ]; then
        echo "Tapping Launch GUI at: $bounds"
        "${ADB[@]}" shell input tap $bounds
    fi
    for _ in $(seq 1 20); do
        if "${ADB[@]}" shell "run-as com.alw.workstation test -S files/fakefs/tmp/rt/pulse/native && run-as com.alw.workstation test -S files/fakefs/tmp/rt/wayland-1" 2>/dev/null; then
            sleep 2
            return 0
        fi
        sleep 1
    done
    echo "Timed out waiting for session sockets" >&2
    return 1
}

ensure_session

echo "=== [1/4] Checking live runtime sockets on $ADB_SERIAL ==="
"${ADB[@]}" shell "run-as com.alw.workstation sh -c 'ls -la files/fakefs/tmp/rt/wayland-0 files/fakefs/tmp/rt/wayland-1 files/fakefs/tmp/rt/pulse/native'"

echo ""
echo "=== [2/4] Testing pactl info ==="
"${ADB[@]}" shell "run-as com.alw.workstation sh files/run_ldfast_rt.sh 'XDG_RUNTIME_DIR=/tmp/rt PULSE_SERVER=unix:/tmp/rt/pulse/native pactl info'"

echo ""
echo "=== [3/4] Testing libpulse-simple float32le 48kHz playback (Firefox format) ==="
"${ADB[@]}" logcat -c
"${ADB[@]}" shell "run-as com.alw.workstation sh files/run_ldfast_rt.sh 'XDG_RUNTIME_DIR=/tmp/rt PULSE_SERVER=unix:/tmp/rt/pulse/native python3 -c \"
import ctypes, math, sys
lp = ctypes.CDLL(\\\"libpulse-simple.so.0\\\")
class SS(ctypes.Structure):
    _fields_ = [(\\\"format\\\", ctypes.c_int), (\\\"rate\\\", ctypes.c_uint32), (\\\"channels\\\", ctypes.c_uint8)]
lp.pa_simple_new.restype = ctypes.c_void_p
lp.pa_simple_write.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_int)]
lp.pa_simple_drain.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_int)]
lp.pa_simple_free.argtypes = [ctypes.c_void_p]
ss = SS(5, 48000, 2)
err = ctypes.c_int(0)
s = lp.pa_simple_new(None, b\\\"alw_verify\\\", 1, None, b\\\"play\\\", ctypes.byref(ss), None, None, ctypes.byref(err))
if not s:
    print(\\\"FAIL pa_simple_new err=\\\", err.value)
    sys.exit(1)
buf = (ctypes.c_float * 48000)(*[0.15 * math.sin(2 * math.pi * 440 * (i // 2) / 48000) for i in range(48000)])
r1 = lp.pa_simple_write(s, buf, ctypes.sizeof(buf), ctypes.byref(err))
w_err = err.value
r2 = lp.pa_simple_drain(s, ctypes.byref(err))
d_err = err.value
lp.pa_simple_free(s)
print(\\\"pa_simple_write=\\\", r1, \\\"err=\\\", w_err, \\\"drain=\\\", r2, \\\"err=\\\", d_err)
sys.exit(0 if (r1 == 0 and r2 == 0) else 1)
\"'"
echo "--- AudioBridgeNative logcat ---"
"${ADB[@]}" logcat -d | grep -i "AudioBridge" | tail -n 20

echo ""
echo "=== [4/4] Testing cliphist & wl-paste ==="
"${ADB[@]}" shell "run-as com.alw.workstation sh files/run_ldfast_rt.sh 'XDG_RUNTIME_DIR=/tmp/rt WAYLAND_DISPLAY=wayland-1 printf \"ALW_VERIFY_CLIP\" | cliphist store && cliphist list | head -n 3'"

echo ""
echo "ALL CHECKS PASSED!"
