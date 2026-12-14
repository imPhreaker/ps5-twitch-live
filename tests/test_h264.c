/* Host test for src/h264.c.
 * usage: test_h264 <file.h264> <width> <height> <profile_idc> <expect_b:0|1> <expect_idr>
 * Exits 0 when the parsed stream matches the expectations. */
#include "h264.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    if (argc != 7) { fprintf(stderr, "bad args\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) return 2;
    fclose(f);

    int max = 100000;
    h264_nal_t *nals = malloc(sizeof(*nals) * (size_t)max);
    int n = h264_split_annexb(buf, (size_t)sz, nals, max);
    int hist[6] = {0}, idr = 0, sps_ok = 0, fails = 0;
    h264_sps_info_t si = {0};
    for (int i = 0; i < n && i < max; i++) {
        if (nals[i].type == H264_NAL_SPS && !sps_ok) sps_ok = h264_parse_sps(nals[i].data, nals[i].len, &si) == 0;
        if (nals[i].type == H264_NAL_IDR) idr++;
        if (nals[i].type == H264_NAL_SLICE || nals[i].type == H264_NAL_IDR) {
            int st = h264_slice_type(&nals[i]);
            hist[(st >= 0 && st < 5) ? st : 5]++;
        }
    }
    printf("%s: nals=%d sps_ok=%d profile=%d level=%d %dx%d poc_type=%d reorder=%d "
           "slices P=%d B=%d I=%d bad=%d idr=%d\n",
           argv[1], n, sps_ok, si.profile_idc, si.level_idc, si.width, si.height, si.poc_type,
           si.max_num_reorder_frames, hist[0], hist[1], hist[2], hist[5], idr);

    int w = atoi(argv[2]), h = atoi(argv[3]), prof = atoi(argv[4]);
    int expect_b = atoi(argv[5]), expect_idr = atoi(argv[6]);
    if (!sps_ok) { puts("FAIL: SPS not parsed"); fails++; }
    if (si.width != w || si.height != h) { printf("FAIL: size %dx%d != %dx%d\n", si.width, si.height, w, h); fails++; }
    if (si.profile_idc != prof) { printf("FAIL: profile %d != %d\n", si.profile_idc, prof); fails++; }
    if ((hist[1] > 0) != expect_b) { printf("FAIL: B slices=%d, expected %s\n", hist[1], expect_b ? ">0" : "0"); fails++; }
    if (hist[5]) { printf("FAIL: %d unparsed slices\n", hist[5]); fails++; }
    if (idr != expect_idr) { printf("FAIL: idr=%d != %d\n", idr, expect_idr); fails++; }
    puts(fails ? "RESULT: FAIL" : "RESULT: PASS");
    return fails ? 1 : 0;
}
