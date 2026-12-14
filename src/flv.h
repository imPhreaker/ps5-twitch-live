/* FLV tag bodies (shared by RTMP messages and .flv files) and a small .flv file writer.
 * Portable C: builds on the PS5 and on Linux. Log tag: [flv]. */
#ifndef PTL_FLV_H
#define PTL_FLV_H

#include <stdint.h>
#include <stdio.h>

#include "bytebuf.h"

/* FLV / RTMP message types */
#define FLV_TAG_AUDIO  8
#define FLV_TAG_VIDEO  9
#define FLV_TAG_SCRIPT 18

typedef struct flv_meta {
    uint32_t width, height;
    double fps;
    uint32_t video_kbps;   /* videodatarate */
    uint32_t audio_kbps;   /* audiodatarate; 0 with has_audio=0 */
    uint32_t audio_rate;   /* 48000 */
    uint32_t audio_channels;
    int has_audio;
    const char *encoder;   /* e.g. "ps5-twitch-live 0.2.0" */
} flv_meta_t;

/* Every builder resets `out` and writes one complete tag body (no 11-byte FLV tag header).
 * Return 0 on success, <0 on bad input or allocation failure. */

/* "@setDataFrame", "onMetaData", ECMA array with duration 0, width, height, framerate,
 * videocodecid 7, videodatarate, audiocodecid 10, audiodatarate, audiosamplerate,
 * audiosamplesize 16, stereo, encoder. For RTMP; for a file use flv_onmetadata (no "@setDataFrame"). */
int flv_setdataframe(bytebuf_t *out, const flv_meta_t *m);
int flv_onmetadata(bytebuf_t *out, const flv_meta_t *m);

/* AVC sequence header: 0x17 0x00 00 00 00 + AVCDecoderConfigurationRecord.
 * sps/pps may include an Annex-B start code; it is stripped. */
int flv_avc_seq_header(bytebuf_t *out, const uint8_t *sps, size_t sps_len,
                       const uint8_t *pps, size_t pps_len);

/* AVC NALU tag: 0x17 (key) / 0x27 (inter), 0x01, CTS (s24 ms), then every NAL of the
 * Annex-B access unit as 4-byte big-endian length + NAL. SPS (7), PPS (8) and AUD (9)
 * NALs are dropped (they travel in the sequence header). Returns -2 when no NAL is left. */
int flv_avc_frame(bytebuf_t *out, const uint8_t *annexb, size_t len, int keyframe, int32_t cts_ms);

/* AAC sequence header: 0xAF 0x00 + 2-byte AudioSpecificConfig (AAC-LC, given rate/channels). */
int flv_aac_seq_header(bytebuf_t *out, uint32_t sample_rate, uint32_t channels);

/* AAC raw frame: 0xAF 0x01 + raw AAC (no ADTS). If the input starts with an ADTS
 * header (0xFFFx) it is stripped. */
int flv_aac_frame(bytebuf_t *out, const uint8_t *aac, size_t len);

/* ---- .flv file writer (for local tests and debug dumps) ---- */
typedef struct flv_file flv_file_t;
flv_file_t *flv_file_open(const char *path, int has_audio, int has_video);
/* Writes the 11-byte tag header, the body and the 4-byte PreviousTagSize. */
int flv_file_write(flv_file_t *f, uint8_t type, uint32_t ts_ms, const uint8_t *body, size_t len);
void flv_file_close(flv_file_t *f);

#endif
