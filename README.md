# ps5-twitch-live

Payload for homebrew-enabled PS5 consoles that streams the screen straight to
Twitch (or any RTMP/RTMPS server), with no PSN, PC or capture card.

**Status: phase 2 — RTMP streaming to a local server** (hardware H.264 + hardware
AAC, FLV over plain RTMP, automatic reconnection). RTMPS/Twitch and the web panel
come in phase 3.

## Credits

Based on [ps5-discord-ng](https://github.com/geodox/ps5-discord-ng) by **geodox**
(MIT). The Avcap2 capture code (`src/avcap.c`), the logging and notification code
(`src/log.c`) and all knowledge of the libSceAvcap2 structures come from that
project. See `LICENSE`.

## Phase 2: streaming

Create `/data/ps5-twitch-live/stream.ini` and send the payload:

```ini
url = rtmp://192.168.0.10:1935/live   ; server URL (rtmp:// only in phase 2)
key = ps5                             ; stream key (never written to the log)
preset = 720p60                       ; 720p30 | 720p60 | 1080p30 | 1080p60 (Twitch bitrates)
video_kbps = 4500                     ; optional override (500..8000)
audio_kbps = 128                      ; hardware AAC, 64..160
seconds = 0                           ; 0 = until stopped
full_screen = 0                       ; 1 = include system UI / Home
dump_flv_s = 0                        ; >0: also save the first N s sent to dump.flv (max 120)
```

To stop: create an empty file `/data/ps5-twitch-live/stop`, or send the payload again
(the new copy asks the old one to stop). Without `stream.ini` the payload runs the
phase 1 capture test below. Test server setup: [docs/mediamtx.md](docs/mediamtx.md).

How it works: video and audio PTS share Avcap2's 240 kHz clock (`info+0x08`); an IDR
is requested every 2 s (the encoder makes none on its own); audio is the console's own
AAC-LC encoder (`OpenAudio` format 1); silent AAC frames are sent while no game runs.
Phase 1 findings: [docs/fase1-resultados.md](docs/fase1-resultados.md).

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
bash build.sh test     # host-side unit tests (H.264 parser, FLV muxer)
bash build.sh e2e      # RTMP client, push/pull and the full pipeline (fake capture)
                       # against a throwaway MediaMTX container, incl. a server restart
```

The image (`build-env/Dockerfile`) is Ubuntu 24.04 + clang-20 + ps5-payload-sdk v0.50.
`build-env/build-upstream.sh` builds the untouched upstream project from `../upstream`.
