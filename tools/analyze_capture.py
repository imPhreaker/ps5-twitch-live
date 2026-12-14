#!/usr/bin/env python3
"""Summarise a phase-1 capture pulled from the PS5 (/data/ps5-twitch-live/).

usage: python analyze_capture.py <folder with video_frames.csv / audio_chunks.csv>
Prints IDR intervals, frame pacing, the unit of info+0x00 and audio rate.
Standard library only."""
import csv
import statistics as st
import sys
from pathlib import Path


def load(path):
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def describe(name, xs, unit):
    if not xs:
        print(f"  {name}: no samples")
        return
    print(f"  {name}: n={len(xs)} min={min(xs):.1f} median={st.median(xs):.1f} "
          f"mean={st.mean(xs):.1f} max={max(xs):.1f} {unit}")


def video(rows):
    print("VIDEO")
    t = [int(r["mono_us"]) for r in rows]
    info0 = [int(r["info_u64_00"]) for r in rows]
    if len(t) < 2:
        print("  not enough frames")
        return
    secs = (t[-1] - t[0]) / 1e6
    print(f"  frames={len(rows)} span={secs:.2f}s fps={(len(rows) - 1) / secs:.2f}")
    describe("arrival delta", [(b - a) / 1000 for a, b in zip(t, t[1:])], "ms")
    d_info = [b - a for a, b in zip(info0, info0[1:])]
    d_mono = [b - a for a, b in zip(t, t[1:])]
    describe("info+0x00 delta", d_info, "units")
    if sum(d_mono):
        ratio = sum(d_info) / sum(d_mono)
        guess = min({"us": 1.0, "90kHz": 0.09, "ms": 0.001, "ns": 1000.0, "100ns": 10.0}.items(),
                    key=lambda kv: abs(kv[1] - ratio))[0]
        print(f"  info+0x00 units per us = {ratio:.5f} -> looks like {guess}")
    idr = [i for i, r in enumerate(rows) if r["idr"] == "1"]
    forced_from = next((i for i, r in enumerate(rows) if r["forced_req"] == "1"), None)
    nat = [(a, b) for a, b in zip(idr, idr[1:]) if forced_from is None or b < forced_from]
    frc = [(a, b) for a, b in zip(idr, idr[1:]) if forced_from is not None and a >= forced_from]
    print(f"  IDR count={len(idr)}; forced requests start at frame {forced_from}")
    describe("natural IDR interval", [(t[b] - t[a]) / 1000 for a, b in nat], "ms")
    describe("forced IDR interval", [(t[b] - t[a]) / 1000 for a, b in frc], "ms")
    types = {}
    for r in rows:
        types[r["slice_type"]] = types.get(r["slice_type"], 0) + 1
    print(f"  first-slice types: {types}")
    sizes = [int(r["size"]) for r in rows]
    print(f"  avg bitrate={sum(sizes) * 8 / secs / 1000:.0f} kbps, inband SPS frames="
          f"{sum(r['inband_sps'] == '1' for r in rows)}")
    flags = {}
    for r in rows:
        k = (r["info_u32_14"], r["idr"])
        flags[k] = flags.get(k, 0) + 1
    print(f"  (info+0x14, idr) combinations: {flags}")


def audio(rows):
    print("AUDIO")
    if len(rows) < 2:
        print("  not enough chunks")
        return
    t = [int(r["mono_us"]) for r in rows]
    b = [int(r["bytes"]) for r in rows]
    frames = sum(b) / 8
    secs = (t[-1] - t[0]) / 1e6
    print(f"  chunks={len(rows)} frames={frames:.0f} span={secs:.2f}s rate~{frames / secs:.0f}/s")
    describe("chunk size", b, "bytes")
    describe("arrival delta", [(y - x) / 1000 for x, y in zip(t, t[1:])], "ms")
    info0 = [int(r["info_u64_00"]) for r in rows]
    describe("info+0x00 delta", [y - x for x, y in zip(info0, info0[1:])], "units")
    print(f"  max peak={max(float(r['peak']) for r in rows):.4f}")


def main():
    d = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    if (d / "video_frames.csv").exists():
        video(load(d / "video_frames.csv"))
    if (d / "audio_chunks.csv").exists():
        audio(load(d / "audio_chunks.csv"))


if __name__ == "__main__":
    main()
