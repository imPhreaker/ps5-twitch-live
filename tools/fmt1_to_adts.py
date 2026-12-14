#!/usr/bin/env python3
"""Wrap the length-prefixed raw chunks of probe_audio_fmt1.bin into ADTS so
ffmpeg/players can decode them, assuming AAC-LC, 48 kHz, stereo.

usage: python fmt1_to_adts.py probe_audio_fmt1.bin out.aac"""
import struct
import sys

PROFILE_LC = 1      # ADTS profile field = object type - 1
SR_INDEX_48K = 3
CHANNELS = 2


def adts_header(payload_len):
    n = payload_len + 7
    return bytes([
        0xFF, 0xF1,                                                  # sync, MPEG-4, no CRC
        (PROFILE_LC << 6) | (SR_INDEX_48K << 2) | (CHANNELS >> 2),
        ((CHANNELS & 3) << 6) | (n >> 11),
        (n >> 3) & 0xFF,
        ((n & 7) << 5) | 0x1F,
        0xFC,
    ])


def main():
    data = open(sys.argv[1], "rb").read()
    out, pos, count = bytearray(), 0, 0
    while pos + 4 <= len(data):
        (ln,) = struct.unpack_from("<I", data, pos)
        pos += 4
        chunk = data[pos:pos + ln]
        pos += ln
        out += adts_header(len(chunk)) + chunk
        count += 1
    open(sys.argv[2], "wb").write(out)
    print(f"{count} chunks -> {sys.argv[2]}")


if __name__ == "__main__":
    main()
