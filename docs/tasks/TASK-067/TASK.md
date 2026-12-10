# TASK-067 — Audio Bridge: honor client sample format (mono / 44.1 kHz)

**Status:** Done (2026-12-10)
**Owner:** Hermes / local Linux
**Branch:** `main`
**Write scope:** `bridge/wayland/src/main/cpp/audio_bridge.cpp`

## Problem

Firefox (and any PulseAudio/cubeb client) requesting a **mono 48 kHz** or
**44.1 kHz stereo** audio stream failed to initialize: `OpenCubeb() failed to
init cubeb`, the client disconnected immediately after `CREATE_PLAYBACK_STREAM`,
and the bridge reported `read=256` with no audio — perceived as video glitching
and "underrun" on audio-bearing clips.

Root cause: the bridge's `CREATE_PLAYBACK_STREAM` handler ignored the client's
requested sample spec and always replied with the fixed sink format
(48 kHz / S16 / stereo). A mono client received a stereo stream spec and
rejected it; a 44.1 kHz client received 48 kHz and rejected it. The existing
`convertPcmToOutput` converter was never reached because the stream map stored
the hardcoded stereo format, and `handleAudioPacket` used the output frame size
(4 bytes) instead of the input frame size, corrupting mono/44.1 kHz payloads.

## Fix

1. **`CREATE_PLAYBACK_STREAM`** now stores and replies with the client's
   validated requested format (sample spec, channels, rate) instead of forcing
   48 kHz stereo.
2. **`handleAudioPacket`** computes the input frame size from the stream format
   and converts the packet's input frames to 48 kHz stereo output with a
   fractional resampler offset (`double inFramePos`) for continuity.
3. **`sendPlaybackRequest`** expresses the flow-control credit in the stream's
   own bytes/frame, so a mono or 44.1 kHz client is not told to write
   48 kHz/stereo-sized packets.
4. **`GET_PLAYBACK_LATENCY`** reports the write/read indices in the stream's
   own format bytes (rate- and channel-scaled), so the client computes a sane
   latency instead of 48k/stereo bytes.
5. **`convertPcmToOutput`** takes a `double srcFrameOffset` for sub-frame
   resampler continuity across packets.

## Verification (Xiaomi Pad 8, 2026-12-10)

- `file:///tmp/test_h264_audio.mp4` (720p30 H.264 + **mono** 48 kHz AAC):
  - Bridge log: `Playback stream created (fmt=5/1/48000, ...)` — honors the
    mono request.
  - No `OpenCubeb() failed` warning; client stays connected.
  - `AAudio stats: xrun=0 ring=0/2048`, `read` increasing steadily (~39k
    frames/sec), `handed` increasing — audio flows end-to-end.
  - Video renders (color-bar test pattern visible in screenshot).
- `file:///tmp/test_h264_audio_stereo.mp4` (44.1 kHz stereo): stream created
  with `fmt=3/2/44100`, no cubeb failure.
- `./gradlew test assembleDebug` — BUILD SUCCESSFUL, 0 failures.

## Evidence

- [on-device verification](evidence/verification.md)