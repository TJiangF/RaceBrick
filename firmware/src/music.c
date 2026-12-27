#include "music.h"
#include "storage_layout.h"
#include "extflash.h"
#include "buzzer.h"
#include "audio.h"
#include "app.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_rom_crc.h"

static const char *TAG = "music";

static const int8_t IMA_INDEX[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8
};
_Static_assert(sizeof(music_hdr_t) == 84, "music_hdr_t layout changed");
_Static_assert(offsetof(music_hdr_t, header_crc32) == 32, "header CRC prefix changed");

static const int16_t IMA_STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static music_hdr_t s_hdr;
static bool s_inited;
static bool s_ok;
static char s_err[48];

static void set_err(const char *msg) {
    snprintf(s_err, sizeof s_err, "%s", msg ? msg : "");
}

uint32_t music_crc32_update(uint32_t crc, const void *buf, size_t len) {
    /* Standard CRC-32 (zlib / IEEE), chained: pass the previous return value. */
    return esp_rom_crc32_le(crc, (const uint8_t *)buf, (uint32_t)len);
}

bool music_init(void) {
    if (s_inited) return s_ok;
    s_inited = true;
    s_ok = false;
    set_err("");
    if (!storage_layout_init()) { set_err("no card"); return false; }
    uint32_t moto = storage_layout_moto_bytes();
    uint32_t card = storage_layout_ext_size();
    if (moto < EXT_MUSIC_OFFSET + MUSIC_DATA_OFFSET + sizeof(music_hdr_t) ||
        EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + MUSIC_HDR_BYTES > card) {
        set_err("no space");
        return false;
    }
    music_hdr_t h;
    memset(&h, 0, sizeof h);
    if (!ext_flash_read(EXT_MUSIC_BASE, &h, sizeof h)) { set_err("read"); return false; }
    if (h.magic != MUSIC_MAGIC || h.version != MUSIC_HDR_VER ||
        h.format != MUSIC_FMT_IMA16K || h.sample_rate != MUSIC_SAMPLE_RATE ||
        h.channels != 1 || h.data_bytes == 0 || h.sample_count == 0 ||
        h.duration_ms == 0) {
        set_err("no song");
        return false;
    }
    uint32_t hc = music_crc32_update(0, &h, offsetof(music_hdr_t, header_crc32));
    if (hc != h.header_crc32) { set_err("bad header crc"); return false; }
    if (h.data_bytes != (h.sample_count + 1u) / 2u) { set_err("bad length"); return false; }
    if (h.data_bytes > EXT_MUSIC_MAX - MUSIC_DATA_OFFSET ||
        EXT_MUSIC_OFFSET + MUSIC_DATA_OFFSET + h.data_bytes > moto ||
        EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + h.data_bytes > card) {
        set_err("blob out of range");
        return false;
    }
    h.title[sizeof(h.title) - 1] = 0;
    s_hdr = h;
    s_ok = true;
    ESP_LOGI(TAG, "song stored: fmt=%u rate=%lu bytes=%lu samples=%lu dur=%lums crc=%08lx title='%s'",
             (unsigned)h.format, (unsigned long)h.sample_rate,
             (unsigned long)h.data_bytes, (unsigned long)h.sample_count,
             (unsigned long)h.duration_ms, (unsigned long)h.data_crc32, h.title);
    return true;
}

bool music_reload(void) {
    s_inited = false;
    s_ok = false;
    return music_init();
}

bool music_available(void) { return music_init() && s_ok; }

const music_hdr_t *music_header(void) { return music_available() ? &s_hdr : NULL; }

const char *music_error(void) { return s_err; }

bool music_verify_payload(uint32_t *crc_out, uint32_t *bytes_out) {
    if (crc_out) *crc_out = 0;
    if (bytes_out) *bytes_out = 0;
    if (!music_available()) return false;
    uint8_t buf[512];
    uint32_t off = 0, crc = 0, bytes = 0;
    while (off < s_hdr.data_bytes) {
        uint32_t rem = s_hdr.data_bytes - off;
        int n = rem > sizeof(buf) ? (int)sizeof(buf) : (int)rem;
        if (!ext_flash_read(EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + off, buf, n)) {
            set_err("readback failed");
            return false;
        }
        crc = music_crc32_update(crc, buf, (size_t)n);
        off += (uint32_t)n;
        bytes += (uint32_t)n;
    }
    if (crc_out) *crc_out = crc;
    if (bytes_out) *bytes_out = bytes;
    if (crc != s_hdr.data_crc32) {
        set_err("payload crc mismatch");
        return false;
    }
    set_err("");
    return true;
}

bool music_stream_open(music_stream_t *st) {
    if (!st) return false;
    memset(st, 0, sizeof *st);
    if (!music_available()) return false;
    st->data_bytes = s_hdr.data_bytes;
    st->sample_count = s_hdr.sample_count;
    st->predictor = 0;
    st->step_index = 0;
    st->error = false;
    return true;
}

int music_stream_read(music_stream_t *st, int16_t *out, int max_samples) {
    if (!st || !out || max_samples <= 0) return -1;
    if (st->error) return -1;
    int produced = 0;
    while (produced < max_samples && st->samples_decoded < st->sample_count) {
        int nib;
        if (!st->nibble_pending) {
            if (st->cache_pos >= st->cache_len) {
                if (st->data_pos >= st->data_bytes) break;
                uint32_t rem = st->data_bytes - st->data_pos;
                int chunk = rem > sizeof(st->cache) ? (int)sizeof(st->cache) : (int)rem;
                if (!ext_flash_read(EXT_MUSIC_BASE + MUSIC_DATA_OFFSET + st->data_pos,
                                    st->cache, chunk)) {
                    st->error = true;
                    return produced > 0 ? produced : -1;
                }
                st->data_pos += (uint32_t)chunk;
                st->cache_pos = 0;
                st->cache_len = chunk;
            }
            st->cur_byte = st->cache[st->cache_pos++];
            nib = st->cur_byte & 0x0F;
            st->nibble_pending = true;
        } else {
            nib = (st->cur_byte >> 4) & 0x0F;
            st->nibble_pending = false;
        }
        int32_t step = IMA_STEP[st->step_index];
        int32_t diff = step >> 3;
        if (nib & 1) diff += step >> 2;
        if (nib & 2) diff += step >> 1;
        if (nib & 4) diff += step;
        if (nib & 8) st->predictor -= diff;
        else st->predictor += diff;
        if (st->predictor > 32767) st->predictor = 32767;
        if (st->predictor < -32768) st->predictor = -32768;
        int si = st->step_index + IMA_INDEX[nib & 15];
        if (si < 0) si = 0;
        if (si > 88) si = 88;
        st->step_index = si;
        st->samples_decoded++;
        out[produced++] = (int16_t)st->predictor;
    }
    return produced;
}

bool music_is_playing(void) { return buzzer_music_active(); }

uint32_t music_position_ms(void) {
    if (!music_is_playing()) return 0;
    return buzzer_music_position_ms();
}

uint32_t music_duration_ms(void) {
    return music_available() ? s_hdr.duration_ms : 0;
}

uint32_t music_progress_pct(void) {
    if (!music_available() || !music_is_playing() || s_hdr.duration_ms == 0) return 0;
    uint32_t ms = buzzer_music_position_ms();
    uint32_t pct = (uint32_t)(((uint64_t)ms * 100u) / s_hdr.duration_ms);
    if (pct > 100) pct = 100;
    return pct;
}

bool music_play(void) {
    if (!music_available()) { set_err("no song"); return false; }
    if ((int)g.set_sound_vol <= 0) { set_err("volume 0"); return false; }
    if (music_is_playing()) { set_err("already playing"); return false; }
    int ph = audio_mic_test_phase();
    if (audio_is_recording() || ph == AUDIO_TEST_REC || ph == AUDIO_TEST_PLAY) {
        set_err("mic test busy");
        return false;
    }
    if (!buzzer_play_music()) { set_err("play failed"); return false; }
    set_err("");
    ESP_LOGI(TAG, "play start: %lu samples %lums data=%luB crc=%08lx vol=%d",
             (unsigned long)s_hdr.sample_count, (unsigned long)s_hdr.duration_ms,
             (unsigned long)s_hdr.data_bytes, (unsigned long)s_hdr.data_crc32,
             (int)g.set_sound_vol);
    return true;
}

bool music_stop(void) {
    bool ok = buzzer_music_stop();
    set_err("");
    return ok;
}

void music_status_text(char *buf, int cap) {
    if (!buf || cap <= 0) return;
    if (!music_available()) {
        snprintf(buf, (size_t)cap, "avail=0 playing=0 pos=0ms dur=0ms pct=0%% err=%s",
                 s_err[0] ? s_err : "-");
        return;
    }
    snprintf(buf, (size_t)cap,
             "avail=1 playing=%d pos=%lums dur=%lums pct=%lu%% rate=%lu fmt=%u bytes=%lu crc=%08lx err=%s title='%s'",
             music_is_playing() ? 1 : 0, (unsigned long)music_position_ms(),
             (unsigned long)s_hdr.duration_ms, (unsigned long)music_progress_pct(),
             (unsigned long)s_hdr.sample_rate, (unsigned)s_hdr.format,
             (unsigned long)s_hdr.data_bytes, (unsigned long)s_hdr.data_crc32,
             s_err[0] ? s_err : "-", s_hdr.title);
}
