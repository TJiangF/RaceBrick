#include "buzzer.h"
#include "config.h"
#include "music.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "driver/ledc.h"
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "hal/ledc_ll.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "buzzer";

/* LEDC timer/channel 1 (backlight uses timer/channel 0). 10-bit @ 78.125 kHz
 * is an exact 80 MHz/1024 division; 6.0 RC ~7.2 kHz attenuates the carrier by
 * ~41 dB and the 10-bit duty gives ~60 dB quantization headroom. */
#define BEE_MODE        LEDC_LOW_SPEED_MODE
#define BEE_TIMER       LEDC_TIMER_1
#define BEE_CHAN        LEDC_CHANNEL_1
#define BEE_CARRIER_HZ  78125
#define BEE_CARRIER_FAST_HZ 312500          /* 8-bit 80 MHz/256, extra ~24 dB RC */
#define BEE_CARRIER_SPK_HZ  156250          /* 9-bit 80 MHz/512, speaker default */
#define BEE_DUTY_MID    512
#define BEE_DUTY_RANGE  500       /* full-scale sample -> +-500 (12..1012) */

/* SPEAKER tuning profiles (2026-12-28-speaker-account-track). Headphone
 * branches keep legacy values and are unaffected by the selected profile.
 * A ORIG = pre-2026-12-28 baseline; B CLEAN = default light compression +
 * high ceiling; C RMS = previous loudness build; D MAX = hottest profile. */
typedef struct {
    const char *code;
    const char *name;
    float pre_gain;
    float pcm_thr, pcm_ratio;
    float stream_thr, stream_ratio;
    float ceiling;
    int   tone_fs;       /* oscillator amplitude percent of full scale */
    int   osc_cap;       /* hard cap for speaker oscillator Q15 amplitude */
} spk_profile_t;
#define SPK_PROFILE_COUNT 4
static const spk_profile_t SPK_PROFILES[SPK_PROFILE_COUNT] = {
    { "A", "ORIG",  1.30f, 0.58f, 2.2f, 0.60f, 2.0f, 0.82f, 78, 28000 },
    { "B", "CLEAN", 1.70f, 0.68f, 1.6f, 0.68f, 1.5f, 0.94f, 85, 28000 },
    { "C", "RMS",   2.00f, 0.50f, 2.6f, 0.50f, 2.5f, 0.92f, 85, 28000 },
    { "D", "MAX",   2.40f, 0.45f, 3.0f, 0.45f, 3.0f, 0.96f, 90, 30000 },
};
static volatile int s_spk_profile = 1;   /* B CLEAN default */

#define OUT_RATE        16000
#define PB_CAP          (OUT_RATE * 10)        /* 160k samples = 10 s = 320 KB PSRAM */
#define SRC_CAP         160000                 /* temp resample buffer, 320 KB PSRAM */
#define OUT_FADE        (OUT_RATE * 4 / 1000)  /* 4 ms audio fade (64 samples) */
#define TASK_STACK      8192                   /* PSRAM stack (stream decoder + flash cache) */
#define TASK_PRIO       20                     /* high enough to refill 64 ms ring */
#define TASK_CORE       0                      /* keep off UI/ADC core (CPU1) */
#define PCM_RING_LEN    1024                   /* 64 ms @ 16 kHz, internal DRAM */
#define PCM_RING_MASK   (PCM_RING_LEN - 1)
#define PCM_RING_WAKE   128                    /* 8 ms @ 16 kHz */
#define OSC_MAX_NOTES   96                     /* copied to DRAM for cache-safe ISR */
#define OSC_ENV_SAMPLES (OUT_RATE * 3 / 1000)  /* 3 ms note attack/release */

/* Silent idle (default) output ramps: S-curve duty 0 <-> mid so the 1uF/2k
 * high-pass sees no step (C24/R29 fc ~80 Hz). 40 ms pre-roll before audio and
 * 120 ms tail after fade; 64-segment table is interpolated in the ISR. */
#define OUT_RAMP_UP_MS      40
#define OUT_RAMP_DOWN_MS    120
#define OUT_RAMP_UP_SAMPLES (OUT_RATE * OUT_RAMP_UP_MS / 1000)
#define OUT_RAMP_DOWN_SAMPLES (OUT_RATE * OUT_RAMP_DOWN_MS / 1000)
#define RAMP_STEPS      64
#define RAMP_FULL       (RAMP_STEPS << 16)
#define RAMP_UP_STEP    ((RAMP_STEPS << 16) / OUT_RAMP_UP_SAMPLES)
#define RAMP_DOWN_STEP  ((RAMP_STEPS << 16) / OUT_RAMP_DOWN_SAMPLES)

/* MIC playback downward expander: -38 dBFS RMS source threshold, 2:1 below,
 * 2 ms attack / 180 ms release, 32 ms RMS look-ahead updated every 4 ms
 * (keeps speech onsets intact while cutting amplified room noise ~ -14 dB
 * on rms≈60-80 takes). */
#define MIC_GATE_THR_DB (-38.0f)
#define MIC_GATE_THR    0.012589f   /* 10^(-38/20) amplitude */
#define MIC_GATE_ATT_MS 2.0f
#define MIC_GATE_REL_MS 180.0f
#define MIC_GATE_ATT_STEP (1.0f / (OUT_RATE * MIC_GATE_ATT_MS / 1000.0f))
#define MIC_GATE_REL_STEP (1.0f / (OUT_RATE * MIC_GATE_REL_MS / 1000.0f))
#define MIC_GATE_BLOCK  (OUT_RATE * 4 / 1000) /* 4 ms gain-update block @ OUT_RATE */
#define MIC_GATE_LOOKAHEAD 256      /* 32 ms RMS look-ahead (8 kHz source samples) */

static int s_mute_idle_level = 1;
static int16_t *s_pb_buf;      /* PSRAM rendered output */
static int16_t *s_src_buf;     /* PSRAM processed source for resample */

static SemaphoreHandle_t s_mtx;
static SemaphoreHandle_t s_done_sem;
static SemaphoreHandle_t s_feed_sem;
static TaskHandle_t s_task;
static gptimer_handle_t s_gptimer;

enum { JOB_NONE = 0, JOB_PCM8 = 1, JOB_PCM16 = 2, JOB_TONE = 3, JOB_MELODY = 4, JOB_MUSIC = 5 };
enum { EQ_FLAT = 0, EQ_SPEECH = 1, EQ_MIC = 2, EQ_MUSIC = 3 };

typedef struct {
    int type;
    const void *src;
    int n;
    int rate;
    float gain;
    int eq;
    int min_vol;
    int vol_override;   /* >=0 overrides global volume */
    int freq;
    int ms;             /* 0 = continuous tone */
    const note_t *seq;
    int nseq;
    int timbre;         /* 0 = sine, 1 = horn harmonics (MAX DUDUDU) */
} playjob_t;

static playjob_t s_pending;
static bool s_pending_valid;
static uint32_t s_control_seq;
static volatile bool s_busy;
static volatile int s_vol = 60;
static volatile int s_out_mode = BUZZER_OUT_HEADPHONE;
static volatile bool s_stop_req;

static buzzer_stats_t s_stats;
static uint32_t s_done_count;
static volatile bool s_music_active;
static volatile uint32_t s_music_pos;
static volatile bool s_cb_music;

/* Output-transducer helpers (headphone path returns the exact legacy values). */
static inline bool out_is_speaker(void) {
    return s_out_mode == BUZZER_OUT_SPEAKER;
}
/* Speaker volume mapping: 0 stays mute; mid volumes get ~1.5x (max 100),
 * then the active profile's digital drive into the speaker limiter. */
static const spk_profile_t *spk_profile(void) {
    int i = s_spk_profile;
    if (i < 0 || i >= SPK_PROFILE_COUNT) i = 1;
    return &SPK_PROFILES[i];
}
int buzzer_speaker_profile(void) {
    int i = s_spk_profile;
    return (i < 0 || i >= SPK_PROFILE_COUNT) ? 1 : i;
}
bool buzzer_set_speaker_profile(int profile) {
    if (profile < 0 || profile >= SPK_PROFILE_COUNT) return false;
    s_spk_profile = profile;   /* takes effect on the next playback job */
    return true;
}
const char *buzzer_speaker_profile_code(int profile) {
    if (profile < 0 || profile >= SPK_PROFILE_COUNT) profile = 1;
    return SPK_PROFILES[profile].code;
}
const char *buzzer_speaker_profile_name(int profile) {
    if (profile < 0 || profile >= SPK_PROFILE_COUNT) profile = 1;
    return SPK_PROFILES[profile].name;
}
static int speaker_vol_pct(int v) {
    if (v <= 0) return 0;
    int x = (v * 3 + 1) / 2;
    if (x > 100) x = 100;
    return x;
}
static float out_vol_gain(int v) {
    if (v <= 0) return 0.0f;
    if (out_is_speaker()) return ((float)speaker_vol_pct(v) / 100.0f) * spk_profile()->pre_gain;
    return (float)v / 100.0f;
}

/* ---------------- biquads ---------------- */
typedef struct { float b0, b1, b2, a1, a2, x1, x2, y1, y2; } bq_t;
static void bq_hp(bq_t *b, float fs, float fc, float q) {
    float w0 = 2.0f * (float)M_PI * fc / fs;
    float cw = cosf(w0), sw = sinf(w0), alpha = sw / (2.0f * q);
    float a0 = 1.0f + alpha;
    memset(b, 0, sizeof *b);
    b->b0 = ((1.0f + cw) * 0.5f) / a0;
    b->b1 = (-(1.0f + cw)) / a0;
    b->b2 = ((1.0f + cw) * 0.5f) / a0;
    b->a1 = (-2.0f * cw) / a0;
    b->a2 = (1.0f - alpha) / a0;
}
static void bq_lp(bq_t *b, float fs, float fc, float q) {
    float w0 = 2.0f * (float)M_PI * fc / fs;
    float cw = cosf(w0), sw = sinf(w0), alpha = sw / (2.0f * q);
    float a0 = 1.0f + alpha;
    memset(b, 0, sizeof *b);
    b->b0 = ((1.0f - cw) * 0.5f) / a0;
    b->b1 = (1.0f - cw) / a0;
    b->b2 = ((1.0f - cw) * 0.5f) / a0;
    b->a1 = (-2.0f * cw) / a0;
    b->a2 = (1.0f - alpha) / a0;
}
static void bq_peak(bq_t *b, float fs, float fc, float q, float gain_db) {
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * (float)M_PI * fc / fs;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * q);
    float a0 = 1.0f + alpha / A;
    memset(b, 0, sizeof *b);
    b->b0 = (1.0f + alpha * A) / a0;
    b->b1 = (-2.0f * cw) / a0;
    b->b2 = (1.0f - alpha * A) / a0;
    b->a1 = (-2.0f * cw) / a0;
    b->a2 = (1.0f - alpha / A) / a0;
}
static inline float bq_run(bq_t *b, float x) {
    float y = b->b0 * x + b->b1 * b->x1 + b->b2 * b->x2 - b->a1 * b->y1 - b->a2 * b->y2;
    b->x2 = b->x1; b->x1 = x;
    b->y2 = b->y1; b->y1 = y;
    return y;
}

/* ---------------- callback state ---------------- */
enum { CB_NONE = 0, CB_BUF = 1, CB_OSC = 2 };
enum { OSC_TONE_CONT = 0, OSC_TONE_FIXED = 1, OSC_MELODY = 2 };
enum { STAGE_IDLE = 0, STAGE_UP = 1, STAGE_ACTIVE = 2, STAGE_HOLD = 3, STAGE_DOWN = 4 };

static volatile bool s_cb_active;
static volatile int s_cb_mode;
static volatile int s_stage = STAGE_IDLE;
static bool s_cb_fading;
static int s_cb_fade_left;
static volatile bool s_ramp_up_only;
static volatile bool s_audio_done_flag;
static volatile bool s_ramp_done_flag;
static volatile bool s_timer_running;
static volatile uint32_t s_cb_audio_count;
static volatile uint32_t s_ramp_idx;
static volatile int s_idle_mode = BUZZER_IDLE_QUIET;
static volatile bool s_idle_change;
static uint16_t s_ramp_tab[RAMP_STEPS + 1];

/* Cache-safe ISR state: everything touched by out_alarm() must live in
 * internal DRAM (no flash/PSRAM) because the GPTimer ISR has ESP_INTR_FLAG_IRAM
 * and keeps running while NVS/SPI flash writes disable caches. */
static uint32_t s_cb_len, s_cb_pos;
static int16_t s_pcm_ring[PCM_RING_LEN];
static volatile uint32_t s_ring_wr;
static volatile uint32_t s_ring_rd;
static uint32_t s_ring_total;
static volatile uint32_t s_ring_feed_mark;

/* Current carrier resolution (10-bit 78.125 kHz or 8-bit 312.5 kHz). */
static volatile int s_res_bits = 10;
static volatile uint32_t s_duty_mid = BEE_DUTY_MID;
static volatile uint32_t s_duty_range = BEE_DUTY_RANGE;
static volatile uint32_t s_duty_max = 1023;

static int16_t s_sine[128];
static note_t s_osc_notes[OSC_MAX_NOTES];
static int s_osc_kind;
static int s_osc_nseq, s_osc_i;
static int s_osc_freq;
static int s_osc_timbre;
static uint32_t s_osc_phase, s_osc_inc;
static int32_t s_osc_total, s_osc_pos, s_osc_left;
static int s_osc_amp;        /* Q15 peak amplitude */
static bool s_osc_valid;

static int64_t s_cb_start_us;
static uint32_t s_cb_index;
static int s_cb_max_update_us;
static int s_cb_max_late_us;
static int s_cb_late_count;
static int s_cb_underrun;
static int s_cb_clip_out;
static int s_cb_peak;

static int s_render_peak;
static float s_render_rms;
static int s_render_clip;
static int s_render_gate_thr_db;
static float s_render_gate_min_db;
static float s_render_gate_pct;

static inline int64_t IRAM_ATTR now_us(void) { return esp_timer_get_time(); }

static void amp_enable(bool on) {
#if PIN_MUTE >= 0
    int idle = s_mute_idle_level;
    int active = idle ? 0 : 1;
    gpio_set_level(PIN_MUTE, on ? active : idle);
#else
    (void)on;
#endif
}

void buzzer_set_mute_idle(int level) { s_mute_idle_level = level ? 1 : 0; }
int  buzzer_mute_idle(void) { return s_mute_idle_level; }

/* Direct LEDC low-speed register update (same effect as ledc_set_duty +
 * ledc_update_duty but IRAM-safe, lock-free and ~1 us instead of ~50 us, so it
 * can be called from the GPTimer ISR while caches are disabled). */
static void IRAM_ATTR hw_write_duty(uint32_t duty, bool enable_out) {
    uint32_t mx = s_duty_max;
    if (duty > mx) duty = mx;
    ledc_dev_t *hw = LEDC_LL_GET_HW();
    ledc_ll_set_duty_int_part(hw, BEE_MODE, BEE_CHAN, duty);
    ledc_ll_set_fade_param(hw, BEE_MODE, BEE_CHAN, 1, 1, 0, 1);
    if (enable_out) ledc_ll_set_sig_out_en(hw, BEE_MODE, BEE_CHAN, true);
    ledc_ll_set_duty_start(hw, BEE_MODE, BEE_CHAN);
    ledc_ll_ls_channel_update(hw, BEE_MODE, BEE_CHAN);
}
static void IRAM_ATTR set_duty(uint32_t duty) { hw_write_duty(duty, true); }

static uint32_t IRAM_ATTR ramp_value(uint32_t idx, bool down) {
    uint32_t i = idx >> 16;
    uint32_t mid = (uint32_t)s_duty_mid;
    if (i >= RAMP_STEPS) return down ? 0u : mid;
    uint32_t frac = idx & 0xFFFFu;
    uint32_t a = s_ramp_tab[i], b = s_ramp_tab[i + 1];
    uint32_t f = a + (((b - a) * frac) >> 16);       /* 0..65535 */
    uint32_t d = (f * mid) >> 16;
    return down ? (mid - d) : d;
}

static int carrier_freq_for(int bits) {
    if (bits == 8) return BEE_CARRIER_FAST_HZ;
    if (bits == 9) return BEE_CARRIER_SPK_HZ;
    return BEE_CARRIER_HZ;
}

static uint32_t carrier_mid_for(int bits) {
    if (bits == 8) return 128u;
    if (bits == 9) return 256u;
    return 512u;
}

static void carrier_set_vars(int bits) {
    if (bits == 8) { s_duty_mid = 128u; s_duty_range = 125u; s_duty_max = 255u; }
    else if (bits == 9) { s_duty_mid = 256u; s_duty_range = 248u; s_duty_max = 511u; }
    else { s_duty_mid = 512u; s_duty_range = 500u; s_duty_max = 1023u; }
    s_res_bits = bits;
}

/* Normal quiet-mode playback carrier: headphone=10-bit/78.125k (legacy),
 * speaker=9-bit/156.25k (more RC carrier rejection, still 54 dB SNR). */
static int output_carrier_bits(void) {
    return out_is_speaker() ? 9 : 10;
}
/* Debug idle A/B keeps mid=8-bit/312.5k and fast=10-bit/78.125k. */
static int idle_carrier_bits(int mode) {
    if (mode == BUZZER_IDLE_MID) return 8;
    if (mode == BUZZER_IDLE_FAST) return 10;
    return output_carrier_bits();
}

/* Reconfigure LEDC timer1 only while channel output is disabled (quiet idle). */
static bool carrier_configure(int bits) {
    ledc_timer_config_t t = {
        .speed_mode = BEE_MODE,
        .duty_resolution = bits == 8 ? LEDC_TIMER_8_BIT :
                           bits == 9 ? LEDC_TIMER_9_BIT : LEDC_TIMER_10_BIT,
        .timer_num = BEE_TIMER,
        .freq_hz = carrier_freq_for(bits),
        .clk_cfg = LEDC_AUTO_CLK,
    };
    esp_err_t err = ledc_timer_config(&t);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "carrier %d-bit config failed: %s", bits, esp_err_to_name(err));
        return false;
    }
    carrier_set_vars(bits);
    ledc_dev_t *hw = LEDC_LL_GET_HW();
    ledc_ll_set_duty_int_part(hw, BEE_MODE, BEE_CHAN, 0);
    ledc_ll_set_fade_param(hw, BEE_MODE, BEE_CHAN, 1, 1, 0, 1);
    ledc_ll_set_duty_start(hw, BEE_MODE, BEE_CHAN);
    ledc_ll_set_sig_out_en(hw, BEE_MODE, BEE_CHAN, false);
    ledc_ll_ls_channel_update(hw, BEE_MODE, BEE_CHAN);
    return true;
}

static void output_off(void) {
    ledc_stop(BEE_MODE, BEE_CHAN, 0);   /* sig_out_en=0, idle low, no carrier */
    amp_enable(false);
}

static bool wait_flag(volatile bool *flag, uint32_t timeout_ms) {
    int64_t t0 = now_us();
    while (!*flag && now_us() - t0 < (int64_t)timeout_ms * 1000) {
        xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(20));
    }
    return *flag;
}

/* ---------------- oscillator helpers ---------------- */
static bool IRAM_ATTR osc_next_note(void) {
    if (s_osc_kind == OSC_MELODY) {
        while (s_osc_i < s_osc_nseq) {
            const note_t *nt = &s_osc_notes[s_osc_i++];
            int ms = nt->ms ? nt->ms : 1;
            s_osc_total = (int32_t)ms * OUT_RATE / 1000;
            if (s_osc_total < 1) s_osc_total = 1;
            s_osc_left = s_osc_total;
            s_osc_pos = 0;
            s_osc_freq = nt->freq;
            s_osc_phase = 0;
            s_osc_inc = nt->freq ? (uint32_t)(((uint64_t)nt->freq << 32) / OUT_RATE) : 0;
            s_osc_valid = true;
            return true;
        }
        return false;
    }
    s_osc_total = (s_osc_kind == OSC_TONE_FIXED)
                ? (int32_t)(s_osc_total > 0 ? s_osc_total : 8) : 0x7FFFFFFF;
    s_osc_left = s_osc_total;
    s_osc_pos = 0;
    s_osc_phase = 0;
    s_osc_inc = s_osc_freq ? (uint32_t)(((uint64_t)s_osc_freq << 32) / OUT_RATE) : 0;
    s_osc_valid = true;
    return true;
}

/* ---------------- GPTimer alarm callback (ISR context, cache-safe) ---------------- */
static bool IRAM_ATTR out_alarm(gptimer_handle_t timer,
                                const gptimer_alarm_event_data_t *edata,
                                void *user_ctx) {
    (void)timer; (void)edata; (void)user_ctx;
    if (!s_cb_active) return false;
    int64_t t0 = now_us();
    int64_t ideal = s_cb_start_us + (int64_t)(s_cb_index + 1) * 1000000LL / OUT_RATE;
    int64_t late = t0 - ideal;
    if (late > 0) {
        if ((int)late > s_cb_max_late_us) s_cb_max_late_us = (int)late;
        if (late > 1000) s_cb_late_count++;
    }
    s_cb_index++;

    BaseType_t hp = pdFALSE;
    uint32_t duty = (uint32_t)s_duty_mid;
    int stage = s_stage;

    if (stage == STAGE_UP) {
        uint32_t idx = s_ramp_idx;
        if (idx >= RAMP_FULL) {
            if (s_ramp_up_only) {
                s_stage = STAGE_HOLD;
                s_ramp_up_only = false;
                duty = (uint32_t)s_duty_mid;
                s_audio_done_flag = true;
                __sync_synchronize();
                if (s_done_sem) xSemaphoreGiveFromISR(s_done_sem, &hp);
                goto write_duty;
            }
            s_stage = STAGE_ACTIVE;
            stage = STAGE_ACTIVE;
        } else {
            duty = ramp_value(idx, false);
            uint32_t nxt = idx + (uint32_t)RAMP_UP_STEP;
            s_ramp_idx = nxt >= RAMP_FULL ? RAMP_FULL : nxt;
            goto write_duty;
        }
    }

    if (stage == STAGE_ACTIVE) {
        int32_t out = 0;
        bool done = false;
        if (s_stop_req && !s_cb_fading && s_cb_audio_count == 0) {
            /* Stopped during the silent pre-roll: emit no audio at all. */
            done = true;
            s_cb_fading = true;
            s_cb_fade_left = 0;
        } else {
            s_cb_audio_count++;
            if (s_cb_mode == CB_BUF) {
                if (s_cb_pos < s_cb_len) {
                    uint32_t rd = s_ring_rd;
                    if (rd != s_ring_wr) {
                        out = s_pcm_ring[rd & PCM_RING_MASK];
                        rd++;
                        __sync_synchronize();
                        s_ring_rd = rd;
                        if (rd - s_ring_feed_mark >= PCM_RING_WAKE) {
                            s_ring_feed_mark = rd;
                            if (s_feed_sem) xSemaphoreGiveFromISR(s_feed_sem, &hp);
                        }
                    } else {
                        s_cb_underrun++;
                        if ((s_cb_underrun & 31) == 1 && s_feed_sem)
                            xSemaphoreGiveFromISR(s_feed_sem, &hp);
                        out = 0;
                    }
                    s_cb_pos++;
                    if (s_cb_music) s_music_pos = s_cb_pos;
                }
                if (s_cb_pos >= s_cb_len) done = true;
            } else if (s_cb_mode == CB_OSC) {
                if (!s_osc_valid) {
                    if (!osc_next_note()) {
                        done = true;
                    }
                }
                if (!done && s_osc_valid) {
                    if (s_osc_freq > 0) {
                        s_osc_phase += s_osc_inc;
                        int idx = (int)((s_osc_phase >> 25) & 127u);
                        int32_t sv = s_sine[idx];
                        if (s_osc_timbre) {
                            /* Subtle horn timbre (only MAX DUDUDU): 80% fund +
                             * 14% 2nd + 6% 3rd harmonic; weights sum to 256 so
                             * amplitude stays bounded and other sounds stay sine. */
                            int idx2 = (int)(((s_osc_phase * 2u) >> 25) & 127u);
                            int idx3 = (int)(((s_osc_phase * 3u) >> 25) & 127u);
                            sv = (sv * 205 + (int32_t)s_sine[idx2] * 36 +
                                  (int32_t)s_sine[idx3] * 15) >> 8;
                        }
                        sv = (sv * s_osc_amp) >> 15;
                        int32_t env = 256;
                        if (s_osc_kind != OSC_TONE_CONT) {
                            if (s_osc_pos < OSC_ENV_SAMPLES)
                                env = (int32_t)(s_osc_pos * 256 / OSC_ENV_SAMPLES);
                            int32_t rem = s_osc_total - s_osc_pos;
                            if (rem < OSC_ENV_SAMPLES) {
                                int32_t e2 = rem <= 0 ? 0
                                            : (int32_t)(rem * 256 / OSC_ENV_SAMPLES);
                                if (e2 < env) env = e2;
                            }
                        } else if (s_osc_pos < OSC_ENV_SAMPLES) {
                            env = (int32_t)(s_osc_pos * 256 / OSC_ENV_SAMPLES);
                        }
                        out = (int32_t)(((int64_t)sv * env) >> 8);
                    }
                    s_osc_pos++;
                    s_osc_left--;
                    if (s_osc_left <= 0) {
                        s_osc_valid = false;
                        if (s_osc_kind == OSC_TONE_FIXED ||
                            (s_osc_kind == OSC_MELODY && s_osc_i >= s_osc_nseq)) {
                            done = true;
                        }
                    }
                }
            }

            if (s_stop_req) {
                if (!s_cb_fading) {
                    s_cb_fading = true;
                    s_cb_fade_left = OUT_FADE;
                }
            }
            if (s_cb_fading) {
                if (s_cb_fade_left > 0) {
                    out = (int32_t)(((int64_t)out * s_cb_fade_left) / OUT_FADE);
                    s_cb_fade_left--;
                } else {
                    out = 0;
                    done = true;
                }
            }
        }

        if (out > 32767) { out = 32767; s_cb_clip_out++; }
        if (out < -32768) { out = -32768; s_cb_clip_out++; }
        int a = out < 0 ? -out : out;
        if (a > s_cb_peak) s_cb_peak = a;

        if (done) {
            s_stage = STAGE_HOLD;
            s_audio_done_flag = true;
            __sync_synchronize();
            if (s_done_sem) xSemaphoreGiveFromISR(s_done_sem, &hp);
            duty = (uint32_t)s_duty_mid;
        } else {
            int32_t d = (int32_t)s_duty_mid + ((out * (int32_t)s_duty_range) >> 15);
            int32_t mx = (int32_t)s_duty_max;
            if (d < 0) d = 0;
            if (d > mx) d = mx;
            duty = (uint32_t)d;
        }
    } else if (stage == STAGE_HOLD) {
        duty = (uint32_t)s_duty_mid;
    } else if (stage == STAGE_DOWN) {
        uint32_t idx = s_ramp_idx;
        uint32_t nxt = idx + (uint32_t)RAMP_DOWN_STEP;
        if (idx >= RAMP_FULL || nxt >= RAMP_FULL) {
            s_ramp_idx = RAMP_FULL;
            s_cb_active = false;
            s_ramp_done_flag = true;
            __sync_synchronize();
            int64_t tu0 = now_us();
            set_duty(0);
            int64_t tu1 = now_us();
            int upd = (int)(tu1 - tu0);
            if (upd > s_cb_max_update_us) s_cb_max_update_us = upd;
            if (s_done_sem) xSemaphoreGiveFromISR(s_done_sem, &hp);
            return hp == pdTRUE;
        }
        duty = ramp_value(idx, true);
        s_ramp_idx = nxt;
    } else {
        duty = 0;
    }

write_duty:
    {
        int64_t tu0 = now_us();
        set_duty(duty);
        int64_t tu1 = now_us();
        int upd = (int)(tu1 - tu0);
        if (upd > s_cb_max_update_us) s_cb_max_update_us = upd;
    }
    return hp == pdTRUE;
}

/* ---------------- source read / render ---------------- */
static inline float pcm8_at(const int8_t *p, int i) { return (float)p[i] / 128.0f; }
static inline float pcm16_at(const int16_t *p, int i) { return (float)p[i] / 32768.0f; }

/* Look-ahead RMS target for the MIC playback downward expander: 32 ms window
 * starting at idx so speech opens the gate just before onset while stationary
 * room noise averages smoothly (avoids peak-ratcheting). */
static float mic_gate_target(const int16_t *pcm, int n, int idx) {
    if (!pcm || idx < 0) return 1.0f;
    int end = idx + MIC_GATE_LOOKAHEAD;
    if (end > n) end = n;
    if (end <= idx) return 1.0f;
    float sum = 0.0f;
    for (int i = idx; i < end; i++) {
        float v = (float)pcm[i] / 32768.0f;
        sum += v * v;
    }
    float rms = sqrtf(sum / (float)(end - idx));
    if (rms >= MIC_GATE_THR) return 1.0f;
    return rms / MIC_GATE_THR;   /* 2:1 downward expander */
}

static int render_pcm(const playjob_t *job, int eff_vol) {
    float gain = job->gain;
    if (gain <= 0.0f) return 0;
    int n = job->n;
    int rate = job->rate;
    if (!job->src || n <= 1 || rate <= 0) return 0;
    int out_n = (rate == OUT_RATE) ? n
              : (int)((double)(n - 1) * (double)OUT_RATE / (double)rate + 0.5000001);
    if (out_n < 1) return 0;
    if (out_n > PB_CAP) out_n = PB_CAP;

    bool speaker = out_is_speaker();
    float total_gain = gain * out_vol_gain(eff_vol);
    if (total_gain <= 0.0001f) return 0;

    const int8_t *src8 = (job->type == JOB_PCM8) ? (const int8_t *)job->src : NULL;
    const int16_t *src16 = (job->type == JOB_PCM16) ? (const int16_t *)job->src : NULL;

    float src_step = (float)rate / (float)OUT_RATE;
    bool need_temp = (rate != OUT_RATE);
    bool mic_gate = (job->eq == EQ_MIC) && (job->type == JOB_PCM16) &&
                    (src16 != NULL);
    s_render_gate_thr_db = mic_gate ? (int)MIC_GATE_THR_DB : 0;
    s_render_gate_min_db = 0.0f;
    s_render_gate_pct = 0.0f;
    float gate_gain = 1.0f, gate_target = 1.0f, gate_min = 1.0f;
    int gate_next_block = 0, gate_below = 0;
    bool gate_init = false;
    bq_t aa;
    if (need_temp) {
        if (n > SRC_CAP) n = SRC_CAP;
        bq_t *paa = &aa;
        if (rate > OUT_RATE) bq_lp(paa, (float)rate, 3400.0f, 0.7071f);
        else memset(paa, 0, sizeof *paa);
        for (int i = 0; i < n; i++) {
            float x = src8 ? pcm8_at(src8, i) : pcm16_at(src16, i);
            if (rate > OUT_RATE) x = bq_run(paa, x);
            float q = x * 32767.0f;
            if (q > 32767.0f) q = 32767.0f;
            if (q < -32768.0f) q = -32768.0f;
            s_src_buf[i] = (int16_t)(q >= 0 ? q + 0.5f : q - 0.5f);
        }
        if (rate != OUT_RATE) {
            out_n = (int)((double)(n - 1) * (double)OUT_RATE / (double)rate + 0.5000001);
            if (out_n < 1) return 0;
            if (out_n > PB_CAP) out_n = PB_CAP;
        }
    }

    bq_t hp, pk, lp;
    bq_hp(&hp, (float)OUT_RATE, speaker ? 150.0f : 120.0f, 0.7071f);
    float eq_db = (job->eq == EQ_MIC) ? (speaker ? 3.0f : 3.5f)
                : (job->eq == EQ_SPEECH) ? (speaker ? 2.0f : 1.0f)
                : (job->eq == EQ_MUSIC) ? 2.0f : 0.0f;
    if (eq_db > 0.0f) bq_peak(&pk, (float)OUT_RATE, 2300.0f, 0.9f, eq_db);
    else memset(&pk, 0, sizeof pk);
    if (speaker) bq_lp(&lp, (float)OUT_RATE, 6000.0f, 0.7071f);
    else memset(&lp, 0, sizeof lp);

    const spk_profile_t *sp = speaker ? spk_profile() : NULL;
    const float comp_thr = speaker ? sp->pcm_thr : 0.60f;
    const float comp_ratio = speaker ? sp->pcm_ratio : 2.5f;
    const float ceiling = speaker ? sp->ceiling : 0.88f;
    const float rel = expf(-1.0f / (float)(OUT_RATE * (speaker ? 0.08f : 0.06f)));
    float env = 0.0f;
    double sumsq = 0.0;
    int peak = 0, clips = 0;
    double pos = 0.0;
    double step = need_temp ? (double)rate / (double)OUT_RATE : 1.0;

    for (int o = 0; o < out_n; o++) {
        if (mic_gate) {
            if (!gate_init) {
                gate_target = mic_gate_target(src16, n, 0);
                gate_gain = gate_target;
                gate_next_block = o + MIC_GATE_BLOCK;
                gate_init = true;
            } else if (o >= gate_next_block) {
                int src_idx = need_temp ? (int)pos : o;
                gate_target = mic_gate_target(src16, n, src_idx);
                gate_next_block = o + MIC_GATE_BLOCK;
            }
            if (gate_gain > gate_target) {
                gate_gain -= MIC_GATE_REL_STEP;
                if (gate_gain < gate_target) gate_gain = gate_target;
            } else if (gate_gain < gate_target) {
                gate_gain += MIC_GATE_ATT_STEP;
                if (gate_gain > gate_target) gate_gain = gate_target;
            }
        }
        float x;
        if (!need_temp) {
            x = src8 ? pcm8_at(src8, o) : pcm16_at(src16, o);
        } else {
            int i0 = (int)pos;
            float frac = (float)(pos - (double)i0);
            int i1 = i0 + 1;
            if (i0 >= n) i0 = n - 1;
            if (i1 >= n) i1 = n - 1;
            float a = (float)s_src_buf[i0] / 32768.0f;
            float b = (float)s_src_buf[i1] / 32768.0f;
            x = a + (b - a) * frac;
            pos += step;
        }
        float y = bq_run(&hp, x);
        if (eq_db > 0.0f) y = bq_run(&pk, y);
        if (speaker) y = bq_run(&lp, y);
        if (mic_gate) {
            y *= gate_gain;
            if (gate_gain < gate_min) gate_min = gate_gain;
            if (gate_gain < 0.999f) gate_below++;
        }
        y *= total_gain;
        float ay = fabsf(y);
        if (ay > comp_thr) {
            float c = comp_thr + (ay - comp_thr) / comp_ratio;
            y = (y < 0.0f) ? -c : c;
            ay = c;
        }
        if (ay > env) env = ay;
        else env = env * rel + ay * (1.0f - rel);
        if (env > ceiling) y *= ceiling / env;
        float fade = 1.0f;
        if (o < OUT_FADE) fade = (float)o / (float)OUT_FADE;
        int rem = out_n - 1 - o;
        if (rem < OUT_FADE) {
            float f2 = (float)rem / (float)OUT_FADE;
            if (f2 < fade) fade = f2;
        }
        y *= fade;
        float qf = y * 32767.0f;
        int32_t q;
        if (qf > 32767.0f) { q = 32767; }
        else if (qf < -32768.0f) { q = -32768; }
        else q = (int32_t)(qf >= 0 ? qf + 0.5f : qf - 0.5f);
        if (y > 0.999f || y < -0.999f) clips++;
        s_pb_buf[o] = (int16_t)q;
        int aq = q < 0 ? -q : q;
        if (aq > peak) peak = aq;
        sumsq += (double)q * (double)q;
    }
    s_render_peak = peak;
    s_render_rms = out_n > 0 ? (float)sqrt(sumsq / (double)out_n) : 0.0f;
    s_render_clip = clips;
    if (mic_gate && out_n > 0) {
        s_render_gate_min_db = gate_min > 1e-6f ? 20.0f * log10f(gate_min) : -120.0f;
        s_render_gate_pct = 100.0f * (float)gate_below / (float)out_n;
    }
    return out_n;
}

/* ---------------- playback task ---------------- */
static void log_done(int type, int out_samples, int src_samples, int vol, float gain,
                     int max_upd, int max_late, int late_cnt, int underrun,
                     int clip_out, int peak, float rms) {
    s_done_count++;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_stats.busy = false;
    s_stats.type = type;
    s_stats.rate = OUT_RATE;
    s_stats.samples = out_samples;
    s_stats.source_samples = src_samples;
    s_stats.vol = vol;
    s_stats.gain = gain;
    s_stats.max_update_us = max_upd;
    s_stats.max_late_us = max_late;
    s_stats.late_count = late_cnt;
    s_stats.underrun = underrun;
    s_stats.clip_out = clip_out;
    s_stats.peak = peak;
    s_stats.rms = rms;
    s_stats.gate_thr_db = s_render_gate_thr_db;
    s_stats.gate_min_db = s_render_gate_min_db;
    s_stats.gate_below_pct = s_render_gate_pct;
    s_stats.done_count = s_done_count;
    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "play done type=%d out=%d src=%d vol=%d gain=%.2f peak=%d rms=%.1f "
                  "max_update=%dus max_late=%dus late=%d underrun=%d clip_out=%d",
             type, out_samples, src_samples, vol, (double)gain, peak, (double)rms,
             max_upd, max_late, late_cnt, underrun, clip_out);
    if (s_render_gate_thr_db != 0) {
        ESP_LOGI(TAG, "mic gate: thr=%ddBFS ratio=2:1 min=%.1fdB below=%.0f%% (lookahead %d samples, att %.0fms rel %.0fms)",
                 s_render_gate_thr_db, (double)s_render_gate_min_db,
                 (double)s_render_gate_pct, MIC_GATE_LOOKAHEAD,
                 (double)MIC_GATE_ATT_MS, (double)MIC_GATE_REL_MS);
    }
}

static void update_stats_start(int type, int src_samples, int vol, float gain) {
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    memset(&s_stats, 0, sizeof s_stats);
    s_stats.busy = true;
    s_stats.type = type;
    s_stats.rate = OUT_RATE;
    s_stats.source_samples = src_samples;
    s_stats.vol = vol;
    s_stats.gain = gain;
    s_stats.done_count = s_done_count;
    xSemaphoreGive(s_mtx);
}

static int job_effective_vol(const playjob_t *job) {
    int v = job->vol_override >= 0 ? job->vol_override : (int)s_vol;
    if (job->min_vol > 0 && v < job->min_vol) v = job->min_vol;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return v;
}

/* Idle-only S-curve ramp with no audio (used for quiet entry and idle-mode A/B). */
static bool idle_ramp_start(bool up) {
    if (!s_gptimer) return false;
    xSemaphoreTake(s_done_sem, 0);
    s_audio_done_flag = false;
    s_ramp_done_flag = false;
    s_ramp_idx = 0;
    s_ramp_up_only = up;
    s_cb_audio_count = 0;
    s_cb_fading = false;
    s_cb_fade_left = 0;
    if (up) set_duty(0);       /* enable output at static low before ramp */
    s_cb_start_us = now_us();
    s_cb_index = 0;
    s_cb_active = true;
    __sync_synchronize();
    s_stage = up ? STAGE_UP : STAGE_DOWN;
    __sync_synchronize();
    if (gptimer_start(s_gptimer) != ESP_OK) {
        s_cb_active = false;
        s_ramp_up_only = false;
        s_stage = STAGE_IDLE;
        if (up) output_off();
        return false;
    }
    s_timer_running = true;
    bool ok = wait_flag(up ? &s_audio_done_flag : &s_ramp_done_flag, 600);
    gptimer_stop(s_gptimer);
    s_timer_running = false;
    s_cb_active = false;
    s_ramp_up_only = false;
    s_stage = STAGE_IDLE;
    s_audio_done_flag = false;
    s_ramp_done_flag = false;
    __sync_synchronize();
    if (!ok || !up) output_off();  /* down ends with output disabled low */
    return ok;
}

/* Called from audio_out task when no job remains: quiet mode ramps the PWM
 * baseline from mid to 0 (120 ms) then disables LEDC output / stops GPTimer;
 * fast/mid idle modes stop the timer and keep their 50 % carrier. */
static void buzzer_enter_idle_hw(void) {
    if (s_timer_running) {
        if (s_idle_mode == BUZZER_IDLE_QUIET) {
            if (s_cb_active && s_stage != STAGE_DOWN) {
                s_ramp_done_flag = false;
                s_ramp_idx = 0;
                xSemaphoreTake(s_done_sem, 0);
                __sync_synchronize();
                s_stage = STAGE_DOWN;
                __sync_synchronize();
            }
            wait_flag(&s_ramp_done_flag, 600);
            gptimer_stop(s_gptimer);
            s_timer_running = false;
            s_cb_active = false;
            output_off();
        } else {
            gptimer_stop(s_gptimer);
            s_timer_running = false;
            s_cb_active = false;
        }
    } else if (s_idle_mode == BUZZER_IDLE_QUIET) {
        if (!s_cb_active) output_off();
    }
    s_stage = STAGE_IDLE;
    s_ramp_up_only = false;
    s_audio_done_flag = false;
    s_ramp_done_flag = false;
    __sync_synchronize();
}

/* Task-side refill of the 64 ms DRAM ring from the PSRAM render buffer. */
static void refill_pcm_ring(void) {
    uint32_t wr = s_ring_wr;
    uint32_t rd = s_ring_rd;
    while (wr - rd < PCM_RING_LEN && wr < s_ring_total) {
        s_pcm_ring[wr & PCM_RING_MASK] = s_pb_buf[wr];
        wr++;
    }
    __sync_synchronize();
    s_ring_wr = wr;
}

/* Streaming music DSP (EQ_MUSIC): gentle low cut + presence lift, mild
 * compression, ceiling limiter and 4 ms start/end fades. No noise gate. */
typedef struct {
    bq_t hp, pk, lp;
    bool speaker;
    float env, comp_thr, comp_ratio, ceiling, rel, gain;
    int total, pos, peak, clips;
    double sumsq;
} stream_dsp_t;

static void stream_dsp_init(stream_dsp_t *d, int vol, int total) {
    memset(d, 0, sizeof *d);
    d->speaker = out_is_speaker();
    if (d->speaker) {
        bq_hp(&d->hp, (float)OUT_RATE, 140.0f, 0.7071f);
        bq_peak(&d->pk, (float)OUT_RATE, 2300.0f, 0.8f, 1.5f);
        bq_lp(&d->lp, (float)OUT_RATE, 6000.0f, 0.7071f);
        const spk_profile_t *sp = spk_profile();
        d->comp_thr = sp->stream_thr;
        d->comp_ratio = sp->stream_ratio;
        d->ceiling = sp->ceiling;
        d->rel = expf(-1.0f / (float)(OUT_RATE * 0.08f));
    } else {
        bq_hp(&d->hp, (float)OUT_RATE, 100.0f, 0.7071f);
        bq_peak(&d->pk, (float)OUT_RATE, 2600.0f, 0.8f, 2.5f);
        d->comp_thr = 0.70f;
        d->comp_ratio = 1.8f;
        d->ceiling = 0.88f;
        d->rel = expf(-1.0f / (float)(OUT_RATE * 0.10f));
    }
    d->gain = out_vol_gain(vol);
    d->total = total;
}

static int stream_dsp_process(stream_dsp_t *d, const int16_t *in, int n, int16_t *out) {
    for (int i = 0; i < n; i++) {
        float x = (float)in[i] / 32768.0f;
        float y = bq_run(&d->hp, x);
        y = bq_run(&d->pk, y);
        if (d->speaker) y = bq_run(&d->lp, y);
        y *= d->gain;
        float ay = fabsf(y);
        if (ay > d->comp_thr) {
            float c = d->comp_thr + (ay - d->comp_thr) / d->comp_ratio;
            y = (y < 0.0f) ? -c : c;
            ay = c;
        }
        if (ay > d->env) d->env = ay;
        else d->env = d->env * d->rel + ay * (1.0f - d->rel);
        if (d->env > d->ceiling) y *= d->ceiling / d->env;
        float fade = 1.0f;
        if (d->pos < OUT_FADE) fade = (float)d->pos / (float)OUT_FADE;
        int rem = d->total - 1 - d->pos;
        if (rem < OUT_FADE) {
            float f2 = (float)rem / (float)OUT_FADE;
            if (f2 < fade) fade = f2;
        }
        y *= fade;
        float qf = y * 32767.0f;
        int32_t q;
        if (qf > 32767.0f) q = 32767;
        else if (qf < -32768.0f) q = -32768;
        else q = (int32_t)(qf >= 0 ? qf + 0.5f : qf - 0.5f);
        if (y > 0.999f || y < -0.999f) d->clips++;
        out[i] = (int16_t)q;
        int aq = q < 0 ? -q : q;
        if (aq > d->peak) d->peak = aq;
        d->sumsq += (double)q * (double)q;
        d->pos++;
    }
    return n;
}

/* Decode/filter more stream samples into the DRAM ring. Returns -1 on error. */
static int stream_fill_ring(music_stream_t *st, stream_dsp_t *d, bool *eof) {
    uint32_t wr = s_ring_wr;
    uint32_t rd = s_ring_rd;
    int ret = 0;
    while (!*eof && (wr - rd) < PCM_RING_LEN) {
        int room = (int)(PCM_RING_LEN - (wr - rd));
        if (room > 128) room = 128;
        int16_t pin[128], pout[128];
        int got = music_stream_read(st, pin, room);
        if (got < 0) { ret = -1; break; }
        if (got == 0) {
            *eof = true;
            if (st->samples_decoded < st->sample_count) ret = -1;
            break;
        }
        int lv = (int)s_vol;
        if (lv < 0) lv = 0;
        if (lv > 100) lv = 100;
        d->gain = out_vol_gain(lv);     /* SOUND VOLUME applies live while playing */
        stream_dsp_process(d, pin, got, pout);
        for (int i = 0; i < got; i++) {
            s_pcm_ring[wr & PCM_RING_MASK] = pout[i];
            wr++;
        }
    }
    __sync_synchronize();
    s_ring_wr = wr;
    return ret;
}

/* Clear music-active/UI state unless a newer music job is already queued.
 * Called from the audio_out task only. */
static void music_finish_state(void) {
    bool keep_new = false;
    if (s_mtx) {
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        keep_new = s_pending_valid && s_pending.type == JOB_MUSIC;
        xSemaphoreGive(s_mtx);
    }
    if (!keep_new) {
        s_cb_music = false;
        s_music_pos = 0;
        s_music_active = false;
    }
}

static void run_job(const playjob_t *job, uint32_t token) {
    int vol = job_effective_vol(job);
    float gain = job->gain > 0.0f ? job->gain : 1.0f;
    if (vol <= 0) {
        ESP_LOGW(TAG, "play muted (type=%d vol=0)", job->type);
        return;
    }

    s_render_gate_thr_db = 0;
    s_render_gate_min_db = 0.0f;
    s_render_gate_pct = 0.0f;
    int out_n = 0;
    bool is_music = (job->type == JOB_MUSIC);
    bool is_pcm = (job->type == JOB_PCM8 || job->type == JOB_PCM16);
    music_stream_t mst;
    stream_dsp_t mdsp;
    bool music_eof = false;
    int music_total = 0;
    s_cb_music = false;
    if (is_music) {
        if (!music_stream_open(&mst)) {
            ESP_LOGW(TAG, "music stream open failed");
            music_finish_state();
            return;
        }
        music_total = (int)mst.sample_count;
        if (music_total <= 0) { music_finish_state(); return; }
        if (token != s_control_seq) { music_finish_state(); return; }
        update_stats_start(job->type, music_total, vol, gain);
        s_render_peak = 0;
        s_render_rms = 0.0f;
        s_render_clip = 0;
        stream_dsp_init(&mdsp, vol, music_total);
        s_ring_wr = 0;
        s_ring_rd = 0;
        s_ring_feed_mark = 0;
        s_ring_total = (uint32_t)music_total;
        __sync_synchronize();
        s_cb_len = (uint32_t)music_total;
        s_cb_pos = 0;
        s_cb_mode = CB_BUF;
        s_music_pos = 0;
        s_cb_music = true;
        if (stream_fill_ring(&mst, &mdsp, &music_eof) < 0) {
            ESP_LOGW(TAG, "music stream initial read failed");
            music_finish_state();
            return;
        }
        out_n = music_total;
    } else if (is_pcm) {
        out_n = render_pcm(job, vol);
        if (out_n <= 0) {
            ESP_LOGW(TAG, "render empty/failed (type=%d)", job->type);
            return;
        }
        if (token != s_control_seq) return;
        update_stats_start(job->type, job->n, vol, gain);
        s_ring_wr = 0;
        s_ring_rd = 0;
        s_ring_feed_mark = 0;
        s_ring_total = (uint32_t)out_n;
        __sync_synchronize();
        refill_pcm_ring();
        s_cb_len = (uint32_t)out_n;
        s_cb_pos = 0;
        s_cb_mode = CB_BUF;
    } else if (job->type == JOB_TONE || job->type == JOB_MELODY) {
        if (job->type == JOB_MELODY && (!job->seq || job->nseq <= 0)) return;
        if (token != s_control_seq) return;
        update_stats_start(job->type, job->n, vol, gain);
        s_osc_kind = (job->type == JOB_MELODY) ? OSC_MELODY
                   : (job->ms > 0 ? OSC_TONE_FIXED : OSC_TONE_CONT);
        if (job->type == JOB_MELODY) {
            int n = job->nseq;
            if (n > OSC_MAX_NOTES) n = OSC_MAX_NOTES;
            for (int i = 0; i < n; i++) s_osc_notes[i] = job->seq[i];
            s_osc_nseq = n;
        } else {
            s_osc_nseq = 0;
        }
        s_osc_i = 0;
        s_osc_freq = job->freq;
        s_osc_timbre = job->timbre;
        int osc_cap = 28000;
        if (out_is_speaker()) {
            const spk_profile_t *sp = spk_profile();
            int sv = speaker_vol_pct(vol);
            s_osc_amp = (int)(((int64_t)sv * 32767 * sp->tone_fs / 100) / 100);
            osc_cap = sp->osc_cap;
        } else {
            s_osc_amp = (int)(((int64_t)vol * 32767 * 85 / 100) / 100); /* 0.85 FS */
        }
        if (s_osc_amp > osc_cap) s_osc_amp = osc_cap;
        s_osc_valid = false;
        s_osc_total = (s_osc_kind == OSC_TONE_FIXED) ? (int32_t)job->ms * OUT_RATE / 1000 : 0;
        if (s_osc_kind == OSC_TONE_FIXED && s_osc_total < 1) s_osc_total = 1;
        s_cb_mode = CB_OSC;
    } else {
        return;
    }

    s_cb_max_update_us = 0;
    s_cb_max_late_us = 0;
    s_cb_late_count = 0;
    s_cb_underrun = 0;
    s_cb_clip_out = 0;
    s_cb_peak = 0;
    s_cb_audio_count = 0;
    s_cb_fading = false;
    s_cb_fade_left = 0;
    s_audio_done_flag = false;
    s_ramp_done_flag = false;
    s_ramp_up_only = false;
    xSemaphoreTake(s_done_sem, 0);   /* drain stale */
    xSemaphoreTake(s_feed_sem, 0);

    if (s_timer_running) {
        /* Preempted/back-to-back job: ISR is in STAGE_HOLD at mid baseline;
         * source fields are ready, so start audio on the next OUT_RATE tick. */
        s_stop_req = false;
        if (token != s_control_seq) {
            if (is_music) music_finish_state();
            return;
        }
        __sync_synchronize();
        s_stage = STAGE_ACTIVE;
        __sync_synchronize();
    } else {
        int want_bits = idle_carrier_bits(s_idle_mode);
        if (s_res_bits != want_bits) {
            if (!carrier_configure(want_bits)) {
                log_done(job->type, 0, job->n, vol, gain, 0, 0, 0, 1, 0, 0, 0);
                return;
            }
        }
        s_cb_start_us = now_us();
        s_cb_index = 0;
        if (s_idle_mode == BUZZER_IDLE_QUIET) {
            set_duty(0);             /* enable output at static low */
            s_ramp_idx = 0;
            s_cb_active = true;
            __sync_synchronize();
            s_stage = STAGE_UP;      /* 40 ms S-curve pre-roll, then audio */
        } else {
            set_duty((uint32_t)s_duty_mid);
            s_cb_active = true;
            __sync_synchronize();
            s_stage = STAGE_ACTIVE;
        }
        s_stop_req = false;
        __sync_synchronize();
        if (token != s_control_seq) {
            s_cb_active = false;
            s_stage = STAGE_IDLE;
            if (s_idle_mode == BUZZER_IDLE_QUIET) output_off();
            if (is_music) music_finish_state();
            return;
        }
        if (gptimer_start(s_gptimer) != ESP_OK) {
            ESP_LOGE(TAG, "gptimer_start failed");
            s_cb_active = false;
            s_stage = STAGE_IDLE;
            if (s_idle_mode == BUZZER_IDLE_QUIET) output_off();
            if (is_music) music_finish_state();
            log_done(job->type, 0, job->n, vol, gain, 0, 0, 0, 1, 0, 0, 0);
            return;
        }
        s_timer_running = true;
    }

    /* Wait for the audio part to complete (ISR enters STAGE_HOLD at mid).
     * For PCM/music keep the DRAM ring topped up while the ISR drains it. */
    while (!s_audio_done_flag) {
        if (is_music) {
            if (!music_eof) {
                if (xSemaphoreTake(s_feed_sem, pdMS_TO_TICKS(10)) == pdTRUE) { }
                if (stream_fill_ring(&mst, &mdsp, &music_eof) < 0) {
                    ESP_LOGW(TAG, "music stream read error at %lu/%lu",
                             (unsigned long)mst.samples_decoded,
                             (unsigned long)mst.sample_count);
                    s_stop_req = true;
                    music_eof = true;
                }
            } else {
                xSemaphoreTake(s_feed_sem, pdMS_TO_TICKS(10));
            }
        } else if (is_pcm) {
            if (xSemaphoreTake(s_feed_sem, pdMS_TO_TICKS(10)) == pdTRUE)
                refill_pcm_ring();
            else
                refill_pcm_ring();
        } else {
            xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(100));
        }
    }

    bool more;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    more = s_pending_valid;
    bool keep_music = is_music && more && s_pending.type == JOB_MUSIC;
    if (is_music && !keep_music) {
        s_cb_music = false;
        s_music_pos = 0;
        s_music_active = false;
    }
    xSemaphoreGive(s_mtx);
    if (!more) buzzer_enter_idle_hw();
    if (is_music) {
        s_render_peak = mdsp.peak;
        s_render_rms = mdsp.pos > 0 ? sqrtf((float)(mdsp.sumsq / (double)mdsp.pos)) : 0.0f;
        s_render_clip = mdsp.clips;
    }
    int peak = is_pcm ? s_render_peak
             : is_music ? (s_render_peak > s_cb_peak ? s_render_peak : s_cb_peak)
             : s_cb_peak;
    float rms = is_pcm ? s_render_rms : is_music ? s_render_rms : 0.0f;
    int clips = s_cb_clip_out + ((is_pcm || is_music) ? s_render_clip : 0);
    int played = is_music ? (int)s_cb_pos : is_pcm ? out_n : (int)s_cb_audio_count;
    log_done(job->type, played, is_music ? music_total : job->n, vol, gain,
             s_cb_max_update_us, s_cb_max_late_us,
             s_cb_late_count, s_cb_underrun, clips, peak, rms);
}

static void buzzer_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "playback task up (carrier=%dHz/10-bit, out=%dHz GPTimer ISR, idle=%s)",
             (int)ledc_get_freq(BEE_MODE, BEE_TIMER), OUT_RATE,
             s_idle_mode == BUZZER_IDLE_QUIET ? "quiet" :
             s_idle_mode == BUZZER_IDLE_MID ? "mid" : "fast");
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            playjob_t job;
            uint32_t token;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (!s_pending_valid) {
                xSemaphoreGive(s_mtx);
                buzzer_enter_idle_hw();
                xSemaphoreTake(s_mtx, portMAX_DELAY);
                if (s_pending_valid) {
                    xSemaphoreGive(s_mtx);
                    continue;
                }
                s_busy = false;
                xSemaphoreGive(s_mtx);
                break;
            }
            job = s_pending;
            s_pending_valid = false;
            token = s_control_seq;
            xSemaphoreGive(s_mtx);
            /* If a newer request/off arrived while preparing this one, skip it. */
            if (token != s_control_seq) continue;
            run_job(&job, token);
        }
    }
}

/* ---------------- public control ---------------- */
static bool enqueue_job(const playjob_t *job) {
    if (!s_task || !s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    if (s_idle_change) {
        xSemaphoreGive(s_mtx);
        return false;
    }
    s_pending = *job;
    s_pending_valid = true;
    s_control_seq++;
    s_stop_req = true;    /* interrupt current job (ignored if idle) */
    s_busy = true;
    s_cb_music = false;
    s_music_pos = 0;
    s_music_active = (job->type == JOB_MUSIC);
    xSemaphoreGive(s_mtx);
    __sync_synchronize();
    xTaskNotifyGive(s_task);
    return true;
}

void buzzer_init(void) {
    size_t m0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#if PIN_MUTE >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_MUTE,
        .mode = GPIO_MODE_INPUT_OUTPUT,
    };
    gpio_config(&io);
#endif
    amp_enable(false);
    for (int i = 0; i < 128; i++) {
        float v = sinf(2.0f * (float)M_PI * (float)i / 128.0f);
        s_sine[i] = (int16_t)(v * 32767.0f);
    }
    for (int i = 0; i <= RAMP_STEPS; i++) {
        float u = (float)i / (float)RAMP_STEPS;
        float f = u * u * (3.0f - 2.0f * u);
        s_ramp_tab[i] = (uint16_t)(f * 65535.0f + 0.5f);
    }
    s_idle_mode = BUZZER_IDLE_QUIET;
    s_stage = STAGE_IDLE;
    s_res_bits = 10;
    s_duty_mid = BEE_DUTY_MID;
    s_duty_range = BEE_DUTY_RANGE;
    s_duty_max = 1023;

    ledc_timer_config_t t = {
        .speed_mode = BEE_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BEE_TIMER,
        .freq_hz = BEE_CARRIER_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    if (ledc_timer_config(&t) != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed (carrier=%d)", BEE_CARRIER_HZ);
    }
    ledc_channel_config_t c = {
        .gpio_num = PIN_BEE,
        .speed_mode = BEE_MODE,
        .channel = BEE_CHAN,
        .timer_sel = BEE_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&c);
    output_off();   /* boot quiet: duty 0, sig_out_en=0, no 78 kHz carrier */

    s_mtx = xSemaphoreCreateMutex();
    s_done_sem = xSemaphoreCreateBinary();
    s_feed_sem = xSemaphoreCreateBinary();
    s_pb_buf = (int16_t *)heap_caps_malloc((size_t)PB_CAP * 2,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_src_buf = (int16_t *)heap_caps_malloc((size_t)SRC_CAP * 2,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mtx || !s_done_sem || !s_feed_sem || !s_pb_buf || !s_src_buf) {
        ESP_LOGE(TAG, "init alloc failed mtx=%p sem=%p feed=%p pb=%p src=%p",
                 s_mtx, s_done_sem, s_feed_sem, s_pb_buf, s_src_buf);
        return;
    }
    gptimer_config_t gc = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = OUT_RATE,
    };
    if (gptimer_new_timer(&gc, &s_gptimer) != ESP_OK) {
        ESP_LOGE(TAG, "gptimer_new_timer failed");
        s_gptimer = NULL;
        return;
    }
    gptimer_alarm_config_t ac = {
        .alarm_count = 1,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    gptimer_set_alarm_action(s_gptimer, &ac);
    gptimer_event_callbacks_t cbs = { .on_alarm = out_alarm };
    esp_err_t reg_err = gptimer_register_event_callbacks(s_gptimer, &cbs, NULL);
    if (reg_err != ESP_OK) {
        ESP_LOGE(TAG, "gptimer_register_event_callbacks failed: %s",
                 esp_err_to_name(reg_err));
    }
    gptimer_enable(s_gptimer);
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(buzzer_task, "audio_out",
                                                    TASK_STACK, NULL, TASK_PRIO,
                                                    &s_task, TASK_CORE,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ok = xTaskCreatePinnedToCore(buzzer_task, "audio_out", TASK_STACK, NULL,
                                     TASK_PRIO, &s_task, TASK_CORE);
    }
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_task = NULL;
        return;
    }
    size_t m1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t p1 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "audio_out ready: LEDC timer1/ch1 GPIO%d carrier=%dHz 10-bit, idle=quiet (duty0/off, GPTimer stopped), pb=%dKB src=%dKB PSRAM, ring=%dB DRAM, prio=%d core=%d (int -%d B, psram -%d B)",
             PIN_BEE, (int)ledc_get_freq(BEE_MODE, BEE_TIMER),
             (int)(PB_CAP * 2 / 1024), (int)(SRC_CAP * 2 / 1024),
             (int)sizeof(s_pcm_ring), TASK_PRIO, TASK_CORE,
             (int)(m0 - m1), (int)(p0 - p1));
}

void buzzer_set_volume(int volume_percent) {
    if (volume_percent < 0) volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    s_vol = volume_percent;
    if (s_vol == 0) buzzer_off();
}

bool buzzer_set_output_mode(int mode) {
    if (mode < BUZZER_OUT_HEADPHONE || mode > BUZZER_OUT_SPEAKER) return false;
    if (!s_mtx || !s_task || !s_gptimer) return false;
    bool busy;
    int old;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    old = s_out_mode;
    busy = s_busy || s_pending_valid || s_timer_running || s_cb_active || s_idle_change;
    if (old == mode) {
        xSemaphoreGive(s_mtx);
        return true;
    }
    if (busy) {
        xSemaphoreGive(s_mtx);
        /* Fade out the current job with the old settings; the next job and
         * the quiet carrier configuration use the new mode. */
        buzzer_off();
        s_out_mode = mode;
        return true;
    }
    s_out_mode = mode;
    xSemaphoreGive(s_mtx);
    if (s_idle_mode == BUZZER_IDLE_QUIET) {
        int bits = output_carrier_bits();
        if (s_res_bits != bits) carrier_configure(bits);
        output_off();
        s_stage = STAGE_IDLE;
    }
    return true;
}

int buzzer_output_mode(void) { return s_out_mode; }

void buzzer_tone(int freq_hz, int volume_percent) {
    if (volume_percent <= 0) { buzzer_off(); return; }
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_TONE;
    j.freq = freq_hz > 0 ? freq_hz : 1000;
    j.ms = 0;
    j.vol_override = volume_percent;
    j.min_vol = 0;
    j.gain = 1.0f;
    enqueue_job(&j);
}

void buzzer_play_tone_ms(int freq_hz, int ms, int volume_percent) {
    if (ms <= 0 || volume_percent <= 0) return;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_TONE;
    j.freq = freq_hz > 0 ? freq_hz : 1000;
    j.ms = ms;
    j.vol_override = volume_percent;
    j.min_vol = 0;
    j.gain = 1.0f;
    enqueue_job(&j);
}

void buzzer_off(void) {
    if (!s_mtx) return;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_pending_valid = false;
    s_control_seq++;
    s_stop_req = true;
    s_cb_music = false;
    s_music_pos = 0;
    s_music_active = false;
    xSemaphoreGive(s_mtx);
    __sync_synchronize();
}

bool buzzer_play_music(void) {
    if (!s_task || !s_mtx) return false;
    if ((int)s_vol <= 0) return false;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_MUSIC;
    j.n = 0;
    j.rate = OUT_RATE;
    j.gain = 1.0f;
    j.eq = EQ_MUSIC;
    j.min_vol = 0;
    j.vol_override = -1;
    return enqueue_job(&j);
}

bool buzzer_music_stop(void) {
    if (!s_mtx) return false;
    s_music_active = false;
    buzzer_off();
    return true;
}

bool buzzer_music_active(void) { return s_music_active; }

uint32_t buzzer_music_position_ms(void) {
    if (!s_music_active) return 0;
    uint32_t s = s_music_pos;
    return (uint32_t)(((uint64_t)s * 1000u) / OUT_RATE);
}

static void play_melody(const note_t *seq, int n, int timbre) {
    if (!seq || n <= 0) return;
    if ((int)s_vol <= 0) return;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_MELODY;
    j.seq = seq;
    j.nseq = n;
    j.vol_override = -1;
    j.gain = 1.0f;
    j.timbre = timbre;
    enqueue_job(&j);
}

void buzzer_play(const note_t *seq, int n) { play_melody(seq, n, 0); }

void buzzer_play_pcm8(const int8_t *pcm, int n, int rate_hz, float gain) {
    if (!pcm || n <= 0 || rate_hz <= 0 || !s_mtx) return;
    float g = gain;
    if (g < 0.05f) g = 0.05f;
    if (g > 4.0f) g = 4.0f;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_PCM8;
    j.src = pcm;
    j.n = n;
    j.rate = rate_hz;
    j.gain = g;
    j.eq = EQ_SPEECH;
    j.min_vol = 0;
    j.vol_override = -1;
    if ((int)s_vol <= 0) return;
    enqueue_job(&j);
}

bool buzzer_play_pcm16(const int16_t *pcm, int n, int rate_hz, float gain,
                       int eq_mode, int min_vol) {
    if (!pcm || n <= 1 || rate_hz <= 0 || !s_mtx) return false;
    if (gain <= 0.0f) gain = 1.0f;
    if (gain > 64.0f) gain = 64.0f;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_PCM16;
    j.src = pcm;
    j.n = n;
    j.rate = rate_hz;
    j.gain = gain;
    j.eq = (eq_mode == BUZZER_EQ_MIC) ? EQ_MIC
          : (eq_mode == BUZZER_EQ_SPEECH) ? EQ_SPEECH
          : (eq_mode == BUZZER_EQ_MUSIC) ? EQ_MUSIC : EQ_FLAT;
    j.min_vol = min_vol;
    j.vol_override = -1;
    int eff = job_effective_vol(&j);
    if (eff <= 0) {
        ESP_LOGW(TAG, "pcm16 muted (vol=0)");
        return false;
    }
    return enqueue_job(&j);
}

void buzzer_play_id(int id) {
    static const note_t confirm[] = {{880, 70}, {1175, 130}};
    static const note_t calib[]   = {{523, 90}, {659, 90}, {784, 90}, {1047, 170}};
    static const note_t fix[]     = {{784, 80}, {988, 80}, {1319, 180}};
    /* Carte Blanq & Maxx Power / Nils van Zandt - "33 Max Verstappen":
     * 128 bpm 4/4, 2-bar phrase = 8 beats = 3750 ms (beat = 468.75 ms),
     * 3 full phrases = 11250 ms = 180000 samples @ 16 kHz.
     * Phrase onset grid (ms): A4 @ 0, A4 @ 352, A4 @ 703, E5 @ 938,
     * rest ~1.17 s, E5 @ 2109, E5 @ 2461, C5 @ 2813, B4 @ 3281,
     * next phrase @ 3750. Horn stabs A/E/C 220-260 ms, B 340 ms. */
    static const note_t maxd[] = {
        /* phrase 1: 0..3750 ms */
        {440, 250}, {0, 102},   /* A4 @    0, next @  352 */
        {440, 250}, {0, 101},   /* A4 @  352, next @  703 */
        {440, 220}, {0, 15},    /* A4 @  703, next @  938 */
        {659, 250}, {0, 921},   /* E5 @  938, next @ 2109 (rest after "tu-tu-du-du") */
        {659, 250}, {0, 102},   /* E5 @ 2109, next @ 2461 */
        {659, 250}, {0, 102},   /* E5 @ 2461, next @ 2813 */
        {523, 260}, {0, 208},   /* C5 @ 2813, next @ 3281 */
        {494, 340}, {0, 129},   /* B4 @ 3281, next @ 3750 */
        /* phrase 2: 3750..7500 ms */
        {440, 250}, {0, 102},
        {440, 250}, {0, 101},
        {440, 220}, {0, 15},
        {659, 250}, {0, 921},
        {659, 250}, {0, 102},
        {659, 250}, {0, 102},
        {523, 260}, {0, 208},
        {494, 340}, {0, 129},
        /* phrase 3: 7500..11250 ms */
        {440, 250}, {0, 102},
        {440, 250}, {0, 101},
        {440, 220}, {0, 15},
        {659, 250}, {0, 921},
        {659, 250}, {0, 102},
        {659, 250}, {0, 102},
        {523, 260}, {0, 208},
        {494, 340}, {0, 129},
    };
    static const note_t lap[] = {{988, 110}, {1319, 120}, {1568, 180}};
    switch (id) {
    case SND_CONFIRM: buzzer_play(confirm, 2); break;
    case SND_CALIB:   buzzer_play(calib, 4); break;
    case SND_FIX:     buzzer_play(fix, 3); break;
    case SND_MAX_DUDUDU: play_melody(maxd, (int)(sizeof(maxd) / sizeof(maxd[0])), 1); break;
    case SND_LAP:     buzzer_play(lap, 3); break;
    default: break;
    }
}

void buzzer_play_id_force(int id) {
    if (!s_mtx) return;
    /* Build sequence via existing tables: reuse buzzer_play with forced volume
     * by temporarily enqueueing a melody job with vol_override 100. */
    static const note_t lap[] = {{988, 110}, {1319, 120}, {1568, 180}};
    const note_t *seq = NULL;
    int n = 0;
    if (id == SND_LAP) { seq = lap; n = 3; }
    else {
        /* For other ids force is unusual; briefly set global volume 100 while
         * enqueueing is not safe for future volume; use dedicated job build. */
        buzzer_play_id(id);
        return;
    }
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_MELODY;
    j.seq = seq;
    j.nseq = n;
    j.vol_override = 100;
    j.gain = 1.0f;
    enqueue_job(&j);
}

int buzzer_idle_mode(void) { return s_idle_mode; }

bool buzzer_set_idle_mode(int mode) {
    if (mode < BUZZER_IDLE_QUIET || mode > BUZZER_IDLE_FAST) return false;
    if (!s_mtx || !s_task || !s_gptimer) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    bool busy = s_busy || s_pending_valid || s_timer_running || s_cb_active;
    if (s_idle_change || busy) {
        xSemaphoreGive(s_mtx);
        return false;
    }
    if (mode == s_idle_mode) {
        xSemaphoreGive(s_mtx);
        return true;
    }
    s_idle_change = true;   /* serializes with enqueue_job() under s_mtx */
    xSemaphoreGive(s_mtx);
    bool ok = true;
    if (s_idle_mode != BUZZER_IDLE_QUIET) {
        /* Ramp existing carrier down to quiet/off before touching resolution. */
        ok = idle_ramp_start(false);
    }
    if (ok) {
        ok = carrier_configure(idle_carrier_bits(mode));
    }
    if (ok) {
        s_idle_mode = mode;
        if (mode != BUZZER_IDLE_QUIET) {
            ok = idle_ramp_start(true);
            if (!ok) {
                s_idle_mode = BUZZER_IDLE_QUIET;
                carrier_configure(output_carrier_bits());
                output_off();
            }
        }
    }
    if (!ok) {
        /* Output is already off/low; restore quiet config for current output mode. */
        s_idle_mode = BUZZER_IDLE_QUIET;
        carrier_configure(output_carrier_bits());
        output_off();
        s_stage = STAGE_IDLE;
    }
    s_idle_change = false;
    return ok;
}

void buzzer_get_idle_info(buzzer_idle_info_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->mode = s_idle_mode;
    out->res_bits = s_res_bits;
    out->timer_running = s_timer_running;
    out->stage = s_stage;
    out->busy = s_busy || s_idle_change;
    out->carrier_hz = (int)ledc_get_freq(BEE_MODE, BEE_TIMER);
    ledc_dev_t *hw = LEDC_LL_GET_HW();
    out->duty_raw = hw->channel_group[BEE_MODE].channel[BEE_CHAN].duty.duty;
    out->duty = out->duty_raw >> 4;
    out->sig_out_en = hw->channel_group[BEE_MODE].channel[BEE_CHAN].conf0.sig_out_en;
    out->gpio_level = gpio_get_level(PIN_BEE);
    out->task_prio = s_task ? (int)uxTaskPriorityGet(s_task) : -1;
    out->task_state = s_task ? (int)eTaskGetState(s_task) : -1;
}

void buzzer_update(void) { /* playback runs in audio_out task */ }

bool buzzer_busy(void) { return s_busy; }

int buzzer_task_prio(void) { return s_task ? (int)uxTaskPriorityGet(s_task) : -1; }

void buzzer_get_stats(buzzer_stats_t *out) {
    if (!out) return;
    if (s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
        *out = s_stats;
        out->busy = s_busy;
        xSemaphoreGive(s_mtx);
    } else {
        memset(out, 0, sizeof *out);
        out->busy = s_busy;
    }
}
