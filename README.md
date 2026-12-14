# ps5-twitch-live

Payload for homebrew-enabled PS5 consoles that streams the screen straight to
Twitch (or any RTMP/RTMPS server), with no PSN, PC or capture card.

**Status: phase 1 — isolated capture test.** The payload records hardware H.264
and PCM audio to files so the capture can be checked on its own. Streaming comes
in later phases.

## Credits

Based on [ps5-discord-ng](https://github.com/geodox/ps5-discord-ng) by **geodox**
(MIT). The Avcap2 capture code (`src/avcap.c`), the logging and notification code
(`src/log.c`) and all knowledge of the libSceAvcap2 structures come from that
project. See `LICENSE`.

## Phase 1: capture test

Sending `out/ps5-twitch-live.elf` to the loader (`elfldr`, port 9021) captures for
30 s (default) and exits. Start a game first: audio only exists while a game runs.

Output in `/data/ps5-twitch-live/`:

| File | Content |
|---|---|
| `ps5-twitch-live.log` | detailed log (`[main]`, `[avcap]`, ...) and end-of-run summaries |
| `capture.h264` | H.264 Annex-B (play with `ffplay -f h264 capture.h264` or VLC) |
| `capture.wav` | 48 kHz stereo 16-bit |
| `video_frames.csv` | one line per frame: timing, Avcap2 info fields, NAL/slice types |
| `audio_chunks.csv` | one line per audio read |
| `probe_audio_fmt1.bin` | only if the audio-format-1 probe opened (length-prefixed chunks) |

Optional `/data/ps5-twitch-live/capture.ini`:

```ini
preset = 1080p60          ; 720p30 | 720p60 | 1080p30 | 1080p60
seconds = 30              ; 5..600
bitrate_kbps = 6000       ; overrides the preset
full_screen = 0           ; 1 = include system UI / Home
force_idr_after_s = 15    ; from this second on, request an IDR every idr_interval_ms (0 = never)
idr_interval_ms = 2000
probe_audio_fmt1 = 1      ; after the capture, try OpenAudio format 1 (experimental)
```

On the PC: `python tools/analyze_capture.py <folder with the CSV files>`.

## Build

Needs Docker. From Git Bash (Windows) or Linux:

```bash
bash build.sh          # -> out/ps5-twitch-live.elf (prints the size)
bash build.sh test     # host-side unit tests
```

The image (`build-env/Dockerfile`) is Ubuntu 24.04 + clang-20 + ps5-payload-sdk v0.50.
`build-env/build-upstream.sh` builds the untouched upstream project from `../upstream`.
