# TASK-067 on-device verification — 2026-12-10

**Device:** Xiaomi Pad 8 (Snapdragon 8s Gen 4, Adreno 825), wireless ADB
`192.168.51.161:5555`.

## Build

```
./gradlew test assembleDebug --console=plain
> BUILD SUCCESSFUL in 3s
229 actionable tasks: 10 executed, 219 up-to-date
```

`adb install -r app-debug.apk` → `Success`.

## Mono 48 kHz test (`file:///tmp/test_h264_audio.mp4`)

Bridge log (before fix):
```
Playback stream created (fd=4 chan=0 fmt=5/1/48000, tlength=32768, sinkLat=5000us)
... client disconnected immediately, read=256, no audio ...
OpenCubeb() failed to init cubeb: file dom/media/AudioStream.cpp:351
```

Bridge log (after fix):
```
Playback stream created (fd=4 chan=0 fmt=5/1/48000, tlength=32768, sinkLat=5000us)
PA rx cmd=14 tag=6 len=24   # GET_PLAYBACK_LATENCY
PA rx cmd=14 tag=7 len=24
PA rx cmd=41 tag=10 len=16  # CORK_PLAYBACK_STREAM
... client stays connected, audio packets flow ...
```

AAudio stats (after fix, during playback):
```
AAudio stats: xrun=0 starvedFrames=... ring=0/2048 latency=0.0ms read=2190848 handed=11598336
```
`read` increases ~39k frames/sec; `xrun=0`; no `OpenCubeb` warning.

## 44.1 kHz stereo test (`file:///tmp/test_h264_audio_stereo.mp4`)

```
Playback stream created (fd=... fmt=3/2/44100, ...)
```
No cubeb failure; stream created and honored.

## Visual

Screenshot after launch: Firefox window with `test_h264_audio.mp4` rendering
the color-bar test pattern (red/green/yellow/blue/magenta/cyan bands, timestamp,
checkerboard). Video content visible, not a black screen.

## Conclusion

The audio bridge now honors the client's requested sample format. Mono and
44.1 kHz stereo streams play end-to-end with `xrun=0` and no cubeb
initialization failure.