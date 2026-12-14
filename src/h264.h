/* Minimal H.264 Annex-B inspection (portable C, no PS5 dependencies).
 * Used for diagnostics in phase 1 and for the FLV muxer later. */
#ifndef PTL_H264_H
#define PTL_H264_H

#include <stddef.h>
#include <stdint.h>

enum {
    H264_NAL_SLICE = 1,
    H264_NAL_IDR = 5,
    H264_NAL_SEI = 6,
    H264_NAL_SPS = 7,
    H264_NAL_PPS = 8,
    H264_NAL_AUD = 9,
};

typedef struct h264_nal {
    const uint8_t *data; /* first byte = NAL header (start code stripped) */
    size_t len;
    int type;
} h264_nal_t;

/* Splits an Annex-B buffer. Returns the NAL count (may exceed max; only max are stored). */
int h264_split_annexb(const uint8_t *buf, size_t len, h264_nal_t *out, int max);

/* Skips a leading 00 00 01 / 00 00 00 01 start code, if any. */
const uint8_t *h264_skip_start_code(const uint8_t *p, size_t len, size_t *out_len);

/* slice_type of a slice NAL (type 1 or 5), folded to 0..4:
 * 0=P 1=B 2=I 3=SP 4=SI. Returns -1 when it cannot be parsed. */
int h264_slice_type(const h264_nal_t *nal);
const char *h264_slice_type_name(int st);

typedef struct h264_sps_info {
    int profile_idc, constraint_flags, level_idc;
    int sps_id, chroma_format_idc;
    int log2_max_frame_num, poc_type, max_num_ref_frames;
    int frame_mbs_only;
    int width, height;              /* after cropping */
    int vui_present;
    int timing_info_present;
    uint32_t num_units_in_tick, time_scale;
    int bitstream_restriction;
    int max_num_reorder_frames;     /* -1 if not signalled */
    int max_dec_frame_buffering;    /* -1 if not signalled */
} h264_sps_info_t;

/* Parses an SPS NAL (header byte included). Returns 0 on success. */
int h264_parse_sps(const uint8_t *nal, size_t len, h264_sps_info_t *out);

#endif
