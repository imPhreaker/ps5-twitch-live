/* FLV tag bodies and a small .flv file writer. Portable C11. Log tag: [flv]. */
#include "flv.h"

#include <stdio.h>
#include <stdlib.h>

#include "amf.h"
#include "h264.h"
#include "log.h"

#define FLV_MAX_NALS 64

static int bb_status(const bytebuf_t *b) { return b->oom ? -1 : 0; }

static int write_meta_body(bytebuf_t *out, const flv_meta_t *m) {
    uint32_t count = 6;
    if (m->has_audio) count += 5;
    if (m->encoder && m->encoder[0]) count += 1;
    amf_string(out, "onMetaData");
    amf_ecma_begin(out, count);
    amf_prop_number(out, "duration", 0);
    amf_prop_number(out, "width", m->width);
    amf_prop_number(out, "height", m->height);
    amf_prop_number(out, "framerate", m->fps);
    amf_prop_number(out, "videocodecid", 7);
    amf_prop_number(out, "videodatarate", m->video_kbps);
    if (m->has_audio) {
        amf_prop_number(out, "audiocodecid", 10);
        amf_prop_number(out, "audiodatarate", m->audio_kbps);
        amf_prop_number(out, "audiosamplerate", m->audio_rate);
        amf_prop_number(out, "audiosamplesize", 16);
        amf_prop_bool(out, "stereo", m->audio_channels == 2);
    }
    if (m->encoder && m->encoder[0]) amf_prop_string(out, "encoder", m->encoder);
    amf_object_end(out);
    return bb_status(out);
}

int flv_onmetadata(bytebuf_t *out, const flv_meta_t *m) {
    if (!out || !m) return -1;
    bb_reset(out);
    return write_meta_body(out, m);
}

int flv_setdataframe(bytebuf_t *out, const flv_meta_t *m) {
    if (!out || !m) return -1;
    bb_reset(out);
    amf_string(out, "@setDataFrame");
    return write_meta_body(out, m);
}

int flv_avc_seq_header(bytebuf_t *out, const uint8_t *sps, size_t sps_len,
                       const uint8_t *pps, size_t pps_len) {
    if (!out || !sps || !pps) return -1;
    sps = h264_skip_start_code(sps, sps_len, &sps_len);
    pps = h264_skip_start_code(pps, pps_len, &pps_len);
    if (sps_len < 4 || pps_len < 1 || sps_len > 0xffff || pps_len > 0xffff) {
        plog("[flv] bad SPS/PPS length (%zu/%zu)", sps_len, pps_len);
        return -1;
    }
    bb_reset(out);
    bb_u8(out, 0x17);
    bb_u8(out, 0x00);
    bb_be24(out, 0); /* composition time */
    bb_u8(out, 1);          /* configurationVersion */
    bb_u8(out, sps[1]);     /* AVCProfileIndication */
    bb_u8(out, sps[2]);     /* profile_compatibility */
    bb_u8(out, sps[3]);     /* AVCLevelIndication */
    bb_u8(out, 0xFF);       /* lengthSizeMinusOne = 3 */
    bb_u8(out, 0xE1);       /* numOfSequenceParameterSets = 1 */
    bb_be16(out, (uint16_t)sps_len);
    bb_put(out, sps, sps_len);
    bb_u8(out, 1);          /* numOfPictureParameterSets */
    bb_be16(out, (uint16_t)pps_len);
    bb_put(out, pps, pps_len);
    return bb_status(out);
}

int flv_avc_frame(bytebuf_t *out, const uint8_t *annexb, size_t len, int keyframe, int32_t cts_ms) {
    if (!out || !annexb || !len) return -1;
    h264_nal_t nals[FLV_MAX_NALS];
    int n = h264_split_annexb(annexb, len, nals, FLV_MAX_NALS);
    if (n > FLV_MAX_NALS) {
        plog("[flv] access unit has %d NALs (max %d)", n, FLV_MAX_NALS);
        return -1;
    }
    bb_reset(out);
    bb_u8(out, keyframe ? 0x17 : 0x27);
    bb_u8(out, 0x01);
    bb_be24(out, (uint32_t)cts_ms & 0xFFFFFFu);
    int kept = 0;
    for (int i = 0; i < n; i++) {
        if (nals[i].type == H264_NAL_SPS || nals[i].type == H264_NAL_PPS ||
            nals[i].type == H264_NAL_AUD || nals[i].len == 0)
            continue;
        if (nals[i].len > 0xFFFFFFFFu) return -1;
        bb_be32(out, (uint32_t)nals[i].len);
        bb_put(out, nals[i].data, nals[i].len);
        kept++;
    }
    if (bb_status(out) < 0) return -1;
    return kept ? 0 : -2;
}

static int aac_rate_index(uint32_t rate) {
    static const uint32_t tab[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                    22050, 16000, 12000, 11025, 8000, 7350 };
    for (int i = 0; i < (int)(sizeof(tab) / sizeof(tab[0])); i++)
        if (tab[i] == rate) return i;
    return -1;
}

int flv_aac_seq_header(bytebuf_t *out, uint32_t sample_rate, uint32_t channels) {
    if (!out) return -1;
    int idx = aac_rate_index(sample_rate);
    if (idx < 0 || channels < 1 || channels > 7) {
        plog("[flv] unsupported AAC config rate=%u ch=%u", (unsigned)sample_rate, (unsigned)channels);
        return -1;
    }
    uint16_t asc = (uint16_t)((2u << 11) | ((unsigned)idx << 7) | (channels << 3));
    bb_reset(out);
    bb_u8(out, 0xAF);
    bb_u8(out, 0x00);
    bb_be16(out, asc);
    return bb_status(out);
}

int flv_aac_frame(bytebuf_t *out, const uint8_t *aac, size_t len) {
    if (!out || !aac || !len) return -1;
    if (len >= 7 && aac[0] == 0xFF && (aac[1] & 0xF6) == 0xF0) {
        size_t hdr = (aac[1] & 0x01) ? 7 : 9; /* protection_absent == 0 -> CRC */
        if (len <= hdr) return -1;
        aac += hdr;
        len -= hdr;
    }
    bb_reset(out);
    bb_u8(out, 0xAF);
    bb_u8(out, 0x01);
    bb_put(out, aac, len);
    return bb_status(out);
}

/* ---- .flv file writer ---- */
struct flv_file {
    FILE *fp;
};

flv_file_t *flv_file_open(const char *path, int has_audio, int has_video) {
    if (!path) return NULL;
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        plog("[flv] cannot open %s", path);
        return NULL;
    }
    uint8_t hdr[13] = { 'F', 'L', 'V', 1, 0, 0, 0, 0, 9, 0, 0, 0, 0 };
    hdr[4] = (uint8_t)((has_audio ? 0x04 : 0) | (has_video ? 0x01 : 0));
    flv_file_t *f = calloc(1, sizeof(*f));
    if (!f || fwrite(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        plog("[flv] cannot write header to %s", path);
        fclose(fp);
        free(f);
        return NULL;
    }
    f->fp = fp;
    return f;
}

int flv_file_write(flv_file_t *f, uint8_t type, uint32_t ts_ms, const uint8_t *body, size_t len) {
    if (!f || !f->fp || (!body && len) || len > 0xFFFFFFu) return -1;
    uint8_t h[11] = {
        type, (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len,
        (uint8_t)(ts_ms >> 16), (uint8_t)(ts_ms >> 8), (uint8_t)ts_ms, (uint8_t)(ts_ms >> 24),
        0, 0, 0
    };
    uint32_t prev = (uint32_t)(11 + len);
    uint8_t t[4] = { (uint8_t)(prev >> 24), (uint8_t)(prev >> 16), (uint8_t)(prev >> 8), (uint8_t)prev };
    if (fwrite(h, 1, sizeof(h), f->fp) != sizeof(h) ||
        (len && fwrite(body, 1, len, f->fp) != len) ||
        fwrite(t, 1, 4, f->fp) != 4) {
        plog("[flv] write failed");
        return -1;
    }
    return 0;
}

void flv_file_close(flv_file_t *f) {
    if (!f) return;
    if (f->fp) fclose(f->fp);
    free(f);
}
