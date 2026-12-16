/* Hardware H.264 + PCM audio capture through libSceAvcap2 (profile 5, ShareScreen).
 * Derived from stream/stream_avcap.c of ps5-discord-ng (c) 2026 geodox, MIT.
 * Every struct offset below comes from that file; nothing here is new reverse
 * engineering except where a comment says ASSUMPTION. */
#ifndef PTL_AVCAP_H
#define PTL_AVCAP_H

#include <stddef.h>
#include <stdint.h>

#define AVCAP_ERR_BUSY    ((int)0x81950008) /* OpenAudio while no game is running */
#define AVCAP_ERR_PRIVACY ((int)0x8195000e) /* ReadVideo on a protected screen */
#define AVCAP_ERR_NOTHING_YET ((int)0x81950002) /* ReadVideo: no frame ready yet (13.60, after a keyframe request) */

#define AVCAP_AUDIO_PCM  0u /* 48 kHz stereo float32 interleaved */
#define AVCAP_AUDIO_OPUS 2u /* system Opus encoder (used by upstream) */

#define AVCAP_VINFO_SIZE 0x70
#define AVCAP_AINFO_SIZE 0x10

typedef struct avcap_cfg {
    uint32_t width;       /* 1280 or 1920 */
    uint32_t height;      /* 720 or 1080 */
    uint32_t fps;         /* 30 or 60 */
    uint32_t bitrate;     /* bps */
    uint32_t full_screen; /* 1 = whole screen incl. Home, 0 = game layer only */
} avcap_cfg_t;

typedef struct avcap avcap_t;

/* Load and resolve libSceAvcap2 + ResourceArbitrator once per process. */
int avcap_global_init(void);

/* Logs GetSupportInformation (32 bytes) and GetVideoOutMode. Needs no open capture. */
void avcap_log_support(void);

avcap_t *avcap_open(const avcap_cfg_t *cfg);
void avcap_close(avcap_t *c);

/* Like avcap_close, but keeps the object and its buffers allocated (leaks ~1.6 MB): for
 * when another thread may still be blocked inside ReadVideo/ReadAudio on it. */
void avcap_abandon(avcap_t *c);

void avcap_request_keyframe(avcap_t *c);

/* SPS / PPS from GetNonVclNalUnitStream2, as returned (Annex-B start code included). */
void avcap_get_sps_pps(const avcap_t *c, const uint8_t **sps, size_t *sps_len,
                       const uint8_t **pps, size_t *pps_len);

/* Blocking read of one encoded frame, exactly as Avcap2 returns it (no SPS/PPS added).
 * *data points into an internal buffer valid until the next call. info receives
 * the raw 0x70-byte info block. Returns bytes, AVCAP_ERR_PRIVACY, or another <0 error. */
int avcap_read_video(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_VINFO_SIZE]);

/* Opens + starts audio in the given format. Returns 0, AVCAP_ERR_BUSY or another <0. */
int avcap_audio_open(avcap_t *c, uint32_t format, uint32_t bps);
void avcap_audio_close(avcap_t *c);
int avcap_audio_is_open(const avcap_t *c);

/* Blocking read of one audio chunk as Avcap2 returns it. */
int avcap_read_audio(avcap_t *c, const uint8_t **data, uint8_t info[AVCAP_AINFO_SIZE]);

#endif
