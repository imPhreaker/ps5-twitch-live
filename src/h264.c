#include "h264.h"

#include <string.h>

int h264_split_annexb(const uint8_t *buf, size_t len, h264_nal_t *out, int max) {
    int count = 0;
    size_t i = 0, start = (size_t)-1;
    while (i + 3 <= len) {
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) {
            if (start != (size_t)-1) {
                size_t end = i;
                while (end > start && buf[end - 1] == 0) end--; /* trailing zero / 4-byte code */
                if (count < max) {
                    out[count].data = buf + start;
                    out[count].len = end - start;
                    out[count].type = buf[start] & 0x1f;
                }
                count++;
            }
            i += 3;
            start = i;
            continue;
        }
        i++;
    }
    if (start != (size_t)-1 && start < len) {
        if (count < max) {
            out[count].data = buf + start;
            out[count].len = len - start;
            out[count].type = buf[start] & 0x1f;
        }
        count++;
    }
    return count;
}

const uint8_t *h264_skip_start_code(const uint8_t *p, size_t len, size_t *out_len) {
    size_t i = 0;
    while (i < len && i < 3 && p[i] == 0) i++;
    if (i >= 2 && i < len && p[i] == 1) {
        *out_len = len - i - 1;
        return p + i + 1;
    }
    *out_len = len;
    return p;
}

/* ---- Exp-Golomb bit reader over RBSP (emulation prevention removed on the fly) ---- */
typedef struct br {
    const uint8_t *p;
    size_t len, byte;
    int bit;     /* next bit, 7..0 */
    int zeros;   /* consecutive zero bytes, for 00 00 03 removal */
    int err;
} br_t;

static void br_init(br_t *b, const uint8_t *p, size_t len) {
    memset(b, 0, sizeof(*b));
    b->p = p;
    b->len = len;
    b->bit = 7;
}

static int br_bit(br_t *b) {
    if (b->byte >= b->len) { b->err = 1; return 0; }
    if (b->bit == 7) {
        /* entering a new byte: drop an emulation-prevention 0x03 after 00 00 */
        if (b->zeros >= 2 && b->p[b->byte] == 3) {
            b->byte++;
            b->zeros = 0;
            if (b->byte >= b->len) { b->err = 1; return 0; }
        }
    }
    int v = (b->p[b->byte] >> b->bit) & 1;
    if (--b->bit < 0) {
        b->zeros = (b->p[b->byte] == 0) ? b->zeros + 1 : 0;
        b->bit = 7;
        b->byte++;
    }
    return v;
}

static uint32_t br_bits(br_t *b, int n) {
    uint32_t v = 0;
    while (n--) v = (v << 1) | (uint32_t)br_bit(b);
    return v;
}

static uint32_t br_ue(br_t *b) {
    int lz = 0;
    while (!br_bit(b)) {
        if (b->err || ++lz > 31) { b->err = 1; return 0; }
    }
    return lz ? ((1u << lz) - 1u + br_bits(b, lz)) : 0u;
}

static int32_t br_se(br_t *b) {
    uint32_t k = br_ue(b);
    return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

int h264_slice_type(const h264_nal_t *nal) {
    if (!nal || nal->len < 2 || (nal->type != H264_NAL_SLICE && nal->type != H264_NAL_IDR)) return -1;
    br_t b;
    br_init(&b, nal->data + 1, nal->len - 1);
    (void)br_ue(&b);              /* first_mb_in_slice */
    uint32_t st = br_ue(&b);      /* slice_type */
    if (b.err || st > 9) return -1;
    return (int)(st % 5);
}

const char *h264_slice_type_name(int st) {
    switch (st) {
    case 0: return "P";
    case 1: return "B";
    case 2: return "I";
    case 3: return "SP";
    case 4: return "SI";
    default: return "?";
    }
}

static void skip_scaling_list(br_t *b, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0) next = (last + br_se(b) + 256) % 256;
        last = (next == 0) ? last : next;
    }
}

static void skip_hrd(br_t *b) {
    uint32_t cpb_cnt = br_ue(b) + 1;
    br_bits(b, 4); br_bits(b, 4);
    for (uint32_t i = 0; i < cpb_cnt && i < 32; i++) { br_ue(b); br_ue(b); br_bit(b); }
    br_bits(b, 5); br_bits(b, 5); br_bits(b, 5); br_bits(b, 5);
}

int h264_parse_sps(const uint8_t *nal, size_t len, h264_sps_info_t *o) {
    memset(o, 0, sizeof(*o));
    o->max_num_reorder_frames = -1;
    o->max_dec_frame_buffering = -1;
    if (!nal || len < 4 || (nal[0] & 0x1f) != H264_NAL_SPS) return -1;

    br_t b;
    br_init(&b, nal + 1, len - 1);
    o->profile_idc = (int)br_bits(&b, 8);
    o->constraint_flags = (int)br_bits(&b, 8);
    o->level_idc = (int)br_bits(&b, 8);
    o->sps_id = (int)br_ue(&b);
    o->chroma_format_idc = 1;
    int p = o->profile_idc;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 ||
        p == 118 || p == 128 || p == 138 || p == 139 || p == 134 || p == 135) {
        o->chroma_format_idc = (int)br_ue(&b);
        if (o->chroma_format_idc == 3) br_bit(&b);
        br_ue(&b); br_ue(&b);   /* bit depths */
        br_bit(&b);             /* qpprime_y_zero_transform_bypass */
        if (br_bit(&b)) {       /* seq_scaling_matrix_present */
            int n = (o->chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < n; i++)
                if (br_bit(&b)) skip_scaling_list(&b, i < 6 ? 16 : 64);
        }
    }
    o->log2_max_frame_num = (int)br_ue(&b) + 4;
    o->poc_type = (int)br_ue(&b);
    if (o->poc_type == 0) {
        br_ue(&b);
    } else if (o->poc_type == 1) {
        br_bit(&b); br_se(&b); br_se(&b);
        uint32_t n = br_ue(&b);
        for (uint32_t i = 0; i < n && i < 256; i++) br_se(&b);
    }
    o->max_num_ref_frames = (int)br_ue(&b);
    br_bit(&b); /* gaps_in_frame_num_allowed */
    uint32_t w_mbs = br_ue(&b) + 1, h_map = br_ue(&b) + 1;
    o->frame_mbs_only = br_bit(&b);
    if (!o->frame_mbs_only) br_bit(&b);
    br_bit(&b); /* direct_8x8_inference */
    uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
    if (br_bit(&b)) { cl = br_ue(&b); cr = br_ue(&b); ct = br_ue(&b); cb = br_ue(&b); }
    int sub_w = (o->chroma_format_idc == 1 || o->chroma_format_idc == 2) ? 2 : 1;
    int sub_h = (o->chroma_format_idc == 1) ? 2 : 1;
    int crop_x = (o->chroma_format_idc == 0) ? 1 : sub_w;
    int crop_y = ((o->chroma_format_idc == 0) ? 1 : sub_h) * (2 - o->frame_mbs_only);
    o->width = (int)(w_mbs * 16) - crop_x * (int)(cl + cr);
    o->height = (int)(h_map * 16 * (2 - o->frame_mbs_only)) - crop_y * (int)(ct + cb);

    o->vui_present = br_bit(&b);
    if (o->vui_present) {
        if (br_bit(&b)) { if (br_bits(&b, 8) == 255) { br_bits(&b, 16); br_bits(&b, 16); } }
        if (br_bit(&b)) br_bit(&b);                    /* overscan */
        if (br_bit(&b)) {                              /* video_signal_type */
            br_bits(&b, 3); br_bit(&b);
            if (br_bit(&b)) { br_bits(&b, 8); br_bits(&b, 8); br_bits(&b, 8); }
        }
        if (br_bit(&b)) { br_ue(&b); br_ue(&b); }      /* chroma_loc */
        o->timing_info_present = br_bit(&b);
        if (o->timing_info_present) {
            o->num_units_in_tick = br_bits(&b, 32);
            o->time_scale = br_bits(&b, 32);
            br_bit(&b);
        }
        int nal_hrd = br_bit(&b);
        if (nal_hrd) skip_hrd(&b);
        int vcl_hrd = br_bit(&b);
        if (vcl_hrd) skip_hrd(&b);
        if (nal_hrd || vcl_hrd) br_bit(&b);
        br_bit(&b); /* pic_struct_present */
        o->bitstream_restriction = br_bit(&b);
        if (o->bitstream_restriction) {
            br_bit(&b); br_ue(&b); br_ue(&b); br_ue(&b); br_ue(&b);
            o->max_num_reorder_frames = (int)br_ue(&b);
            o->max_dec_frame_buffering = (int)br_ue(&b);
        }
    }
    return b.err ? -2 : 0;
}
