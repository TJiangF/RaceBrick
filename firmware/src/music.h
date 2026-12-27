/* Persistent song storage + streaming decoder (external SD NAND moto area).
 *
 * Blob layout at EXT_MUSIC_BASE:
 *   [0..511]   512-byte header (music_hdr_t at offset 0, zero-padded)
 *   [512..]    16 kHz mono IMA ADPCM 4-bit stream (low nibble first)
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSIC_MAGIC         0x554D4252u  /* 'RBMU' little-endian */
#define MUSIC_HDR_VER       1u
#define MUSIC_FMT_IMA16K    1u           /* IMA ADPCM 4-bit, 16 kHz mono */
#define MUSIC_SAMPLE_RATE   16000u
#define MUSIC_HDR_BYTES     512u
#define MUSIC_DATA_OFFSET   512u

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t format;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t reserved0;
    uint32_t data_bytes;     /* ADPCM payload bytes */
    uint32_t sample_count;   /* decoded PCM samples @ sample_rate */
    uint32_t duration_ms;
    uint32_t data_crc32;     /* CRC-32 (zlib) of payload */
    uint32_t header_crc32;   /* CRC-32 of header bytes [0..31] */
    char title[32];
    uint32_t reserved[4];
} music_hdr_t;

typedef struct {
    uint32_t data_pos;
    uint32_t data_bytes;
    uint32_t samples_decoded;
    uint32_t sample_count;
    int32_t predictor;
    int step_index;
    int cache_pos, cache_len;
    uint8_t cur_byte;
    bool nibble_pending;
    bool error;
    uint8_t cache[512];
} music_stream_t;

/* Header/storage (called at boot; cached; safe if no card / no song). */
bool music_init(void);
bool music_reload(void);
bool music_available(void);
const music_hdr_t *music_header(void);
const char *music_error(void);

/* Full payload readback + CRC32 compare against the stored header. */
bool music_verify_payload(uint32_t *crc_out, uint32_t *bytes_out);
uint32_t music_crc32_update(uint32_t crc, const void *buf, size_t len);

/* UI / dbgcon control (streaming through audio_out task). */
bool music_play(void);
bool music_stop(void);
bool music_is_playing(void);
uint32_t music_position_ms(void);
uint32_t music_progress_pct(void);
uint32_t music_duration_ms(void);
void music_status_text(char *buf, int cap);

/* Stream decoder used by audio_out (music_stream_t.open called internally). */
bool music_stream_open(music_stream_t *st);
/* Decode up to max_samples int16 PCM samples; returns >0, 0 at EOF, -1 error. */
int  music_stream_read(music_stream_t *st, int16_t *out, int max_samples);

#ifdef __cplusplus
}
#endif
