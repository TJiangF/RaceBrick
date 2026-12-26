#include "buzzer.h"
#include "config.h"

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
#define BEE_RES         LEDC_TIMER_10_BIT
#define BEE_CARRIER_HZ  78125
#define BEE_DUTY_MID    512
#define BEE_DUTY_RANGE  500       /* full-scale sample -> +-500 (12..1012) */

#define OUT_RATE        8000
#define OUT_PERIOD_US   (1000000 / OUT_RATE)   /* 125 us */
#define PB_CAP          (OUT_RATE * 10)        /* 80k samples = 10 s = 160 KB PSRAM */
#define SRC_CAP         160000                 /* temp resample buffer, 320 KB PSRAM */
#define OUT_FADE        32                     /* 4 ms */
#define TASK_STACK      6144                   /* PSRAM stack */
#define TASK_PRIO       20                     /* high enough to refill 64 ms ring */
#define TASK_CORE       0                      /* keep off UI/ADC core (CPU1) */
#define PCM_RING_LEN    512                    /* 64 ms @ 8 kHz, internal DRAM */
#define PCM_RING_MASK   (PCM_RING_LEN - 1)
#define OSC_MAX_NOTES   96                     /* copied to DRAM for cache-safe ISR */

static int s_mute_idle_level = 1;
static int16_t *s_pb_buf;      /* PSRAM rendered output */
static int16_t *s_src_buf;     /* PSRAM processed source for resample */

static SemaphoreHandle_t s_mtx;
static SemaphoreHandle_t s_done_sem;
static SemaphoreHandle_t s_feed_sem;
static TaskHandle_t s_task;
static gptimer_handle_t s_gptimer;

enum { JOB_NONE = 0, JOB_PCM8 = 1, JOB_PCM16 = 2, JOB_TONE = 3, JOB_MELODY = 4 };
enum { EQ_FLAT = 0, EQ_SPEECH = 1, EQ_MIC = 2 };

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
} playjob_t;

static playjob_t s_pending;
static bool s_pending_valid;
static uint32_t s_control_seq;
static volatile bool s_busy;
static volatile int s_vol = 60;
static volatile bool s_stop_req;

static buzzer_stats_t s_stats;
static uint32_t s_done_count;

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

static volatile bool s_cb_active;
static volatile int s_cb_mode;
static bool s_cb_fading;
static int s_cb_fade_left;
static volatile bool s_cb_done_flag;

/* Cache-safe ISR state: everything touched by out_alarm() must live in
 * internal DRAM (no flash/PSRAM) because the GPTimer ISR has ESP_INTR_FLAG_IRAM
 * and keeps running while NVS/SPI flash writes disable caches. */
static uint32_t s_cb_len, s_cb_pos;
static int16_t s_pcm_ring[PCM_RING_LEN];
static volatile uint32_t s_ring_wr;
static volatile uint32_t s_ring_rd;
static uint32_t s_ring_total;
static volatile uint32_t s_ring_feed_mark;

static int16_t s_sine[128];
static note_t s_osc_notes[OSC_MAX_NOTES];
static int s_osc_kind;
static int s_osc_nseq, s_osc_i;
static int s_osc_freq;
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
static void IRAM_ATTR set_duty(uint32_t duty) {
    if (duty > 1023) duty = 1023;
    ledc_dev_t *hw = LEDC_LL_GET_HW();
    ledc_ll_set_duty_int_part(hw, BEE_MODE, BEE_CHAN, duty);
    ledc_ll_set_fade_param(hw, BEE_MODE, BEE_CHAN, 1, 1, 0, 1);
    ledc_ll_set_sig_out_en(hw, BEE_MODE, BEE_CHAN, true);
    ledc_ll_set_duty_start(hw, BEE_MODE, BEE_CHAN);
    ledc_ll_ls_channel_update(hw, BEE_MODE, BEE_CHAN);
}

static void output_idle(void) {
    set_duty(BEE_DUTY_MID);
    amp_enable(false);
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
    int64_t ideal = s_cb_start_us + (int64_t)(s_cb_index + 1) * OUT_PERIOD_US;
    int64_t late = t0 - ideal;
    if (late > 0) {
        if ((int)late > s_cb_max_late_us) s_cb_max_late_us = (int)late;
        if (late > 1000) s_cb_late_count++;
    }
    s_cb_index++;

    int32_t out = 0;
    bool done = false;
    BaseType_t hp = pdFALSE;

    if (s_cb_mode == CB_BUF) {
        if (s_cb_pos < s_cb_len) {
            uint32_t rd = s_ring_rd;
            if (rd != s_ring_wr) {
                out = s_pcm_ring[rd & PCM_RING_MASK];
                rd++;
                __sync_synchronize();
                s_ring_rd = rd;
                if (rd - s_ring_feed_mark >= 128) {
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
                int32_t s = s_sine[idx];
                s = (s * s_osc_amp) >> 15;
                int32_t env = 256;
                if (s_osc_kind != OSC_TONE_CONT) {
                    if (s_osc_pos < 24) env = (int32_t)(s_osc_pos * 256 / 24);
                    int32_t rem = s_osc_total - s_osc_pos;
                    if (rem < 24) {
                        int32_t e2 = rem <= 0 ? 0 : (int32_t)(rem * 256 / 24);
                        if (e2 < env) env = e2;
                    }
                } else if (s_osc_pos < 24) {
                    env = (int32_t)(s_osc_pos * 256 / 24);
                }
                out = (int32_t)(((int64_t)s * env) >> 8);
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

    if (out > 32767) { out = 32767; s_cb_clip_out++; }
    if (out < -32768) { out = -32768; s_cb_clip_out++; }
    int a = out < 0 ? -out : out;
    if (a > s_cb_peak) s_cb_peak = a;

    int64_t tu0 = now_us();
    int duty = BEE_DUTY_MID + (int)((out * BEE_DUTY_RANGE) >> 15);
    set_duty((uint32_t)duty);
    int64_t tu1 = now_us();
    int upd = (int)(tu1 - tu0);
    if (upd > s_cb_max_update_us) s_cb_max_update_us = upd;

    if (done) {
        set_duty(BEE_DUTY_MID);
        s_cb_active = false;
        s_cb_done_flag = true;
        __sync_synchronize();
        if (s_done_sem) xSemaphoreGiveFromISR(s_done_sem, &hp);
    }
    return hp == pdTRUE;
}

/* ---------------- source read / render ---------------- */
static inline float pcm8_at(const int8_t *p, int i) { return (float)p[i] / 128.0f; }
static inline float pcm16_at(const int16_t *p, int i) { return (float)p[i] / 32768.0f; }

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

    float total_gain = gain * ((float)eff_vol / 100.0f);
    if (total_gain <= 0.0001f) return 0;

    const int8_t *src8 = (job->type == JOB_PCM8) ? (const int8_t *)job->src : NULL;
    const int16_t *src16 = (job->type == JOB_PCM16) ? (const int16_t *)job->src : NULL;

    float src_step = (float)rate / (float)OUT_RATE;
    bool need_temp = (rate != OUT_RATE);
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

    bq_t hp, pk;
    bq_hp(&hp, (float)OUT_RATE, 120.0f, 0.7071f);
    float eq_db = (job->eq == BUZZER_EQ_MIC) ? 3.5f
                : (job->eq == BUZZER_EQ_SPEECH) ? 1.0f : 0.0f;
    if (eq_db > 0.0f) bq_peak(&pk, (float)OUT_RATE, 2300.0f, 0.9f, eq_db);
    else memset(&pk, 0, sizeof pk);

    const float comp_thr = 0.60f;
    const float comp_ratio = 2.5f;
    const float ceiling = 0.88f;
    const float rel = expf(-1.0f / (float)(OUT_RATE * 0.06f));
    float env = 0.0f;
    double sumsq = 0.0;
    int peak = 0, clips = 0;
    double pos = 0.0;
    double step = need_temp ? (double)rate / (double)OUT_RATE : 1.0;

    for (int o = 0; o < out_n; o++) {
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
    s_stats.done_count = s_done_count;
    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "play done type=%d out=%d src=%d vol=%d gain=%.2f peak=%d rms=%.1f "
                  "max_update=%dus max_late=%dus late=%d underrun=%d clip_out=%d",
             type, out_samples, src_samples, vol, (double)gain, peak, (double)rms,
             max_upd, max_late, late_cnt, underrun, clip_out);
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

static void run_job(const playjob_t *job, uint32_t token) {
    int vol = job_effective_vol(job);
    float gain = job->gain > 0.0f ? job->gain : 1.0f;
    if (vol <= 0) {
        ESP_LOGW(TAG, "play muted (type=%d vol=0)", job->type);
        return;
    }

    int out_n = 0;
    bool is_pcm = (job->type == JOB_PCM8 || job->type == JOB_PCM16);
    if (is_pcm) {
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
        s_osc_amp = (int)(((int64_t)vol * 32767 * 85 / 100) / 100); /* 0.85 FS */
        if (s_osc_amp > 28000) s_osc_amp = 28000;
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
    s_cb_fading = false;
    s_cb_fade_left = 0;
    s_cb_done_flag = false;
    xSemaphoreTake(s_done_sem, 0);   /* drain stale */
    xSemaphoreTake(s_feed_sem, 0);

    /* Start timer on the exact 125 us grid. */
    s_cb_start_us = now_us();
    s_cb_index = 0;
    s_cb_active = true;
    s_stop_req = false;
    __sync_synchronize();
    if (token != s_control_seq) {
        s_cb_active = false;
        return;
    }
    if (gptimer_start(s_gptimer) != ESP_OK) {
        ESP_LOGE(TAG, "gptimer_start failed");
        s_cb_active = false;
        output_idle();
        log_done(job->type, 0, job->n, vol, gain, 0, 0, 0, 1, 0, 0, 0);
        return;
    }
    /* Wait for ISR completion or a stop request (ISR fades then signals).
     * For PCM keep the DRAM ring topped up while the ISR drains it. */
    while (!s_cb_done_flag) {
        if (is_pcm) {
            if (xSemaphoreTake(s_feed_sem, pdMS_TO_TICKS(10)) == pdTRUE)
                refill_pcm_ring();
            else
                refill_pcm_ring();
        } else {
            xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(100));
        }
    }
    gptimer_stop(s_gptimer);
    s_cb_active = false;
    output_idle();
    int peak = is_pcm ? s_render_peak : s_cb_peak;
    float rms = is_pcm ? s_render_rms : 0.0f;
    int clips = s_cb_clip_out + (is_pcm ? s_render_clip : 0);
    log_done(job->type, is_pcm ? out_n : (int)s_cb_index,
             job->n, vol, gain, s_cb_max_update_us, s_cb_max_late_us,
             s_cb_late_count, s_cb_underrun, clips, peak, rms);
}

static void buzzer_task(void *arg) {
    (void)arg;
    ESP_LOGI(TAG, "playback task up (carrier=%dHz/10-bit, out=%dHz GPTimer ISR)",
             (int)ledc_get_freq(BEE_MODE, BEE_TIMER), OUT_RATE);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            playjob_t job;
            uint32_t token;
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            if (!s_pending_valid) {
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
            if (token != s_control_seq) continue;
            /* loop to pick next pending if any; sets busy=false when empty */
        }
    }
}

/* ---------------- public control ---------------- */
static bool enqueue_job(const playjob_t *job) {
    if (!s_task || !s_mtx) return false;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_pending = *job;
    s_pending_valid = true;
    s_control_seq++;
    s_stop_req = true;    /* interrupt current job (ignored if idle) */
    s_busy = true;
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

    ledc_timer_config_t t = {
        .speed_mode = BEE_MODE,
        .duty_resolution = BEE_RES,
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
        .duty = BEE_DUTY_MID,
        .hpoint = 0,
    };
    ledc_channel_config(&c);
    output_idle();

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
    ESP_LOGI(TAG, "audio_out ready: LEDC timer1/ch1 GPIO%d carrier=%dHz 10-bit, pb=%dKB src=%dKB PSRAM, GPTimer %dHz ISR, ring=%dB DRAM, prio=%d core=%d (int -%d B, psram -%d B)",
             PIN_BEE, (int)ledc_get_freq(BEE_MODE, BEE_TIMER),
             (int)(PB_CAP * 2 / 1024), (int)(SRC_CAP * 2 / 1024), OUT_RATE,
             (int)sizeof(s_pcm_ring), TASK_PRIO, TASK_CORE,
             (int)(m0 - m1), (int)(p0 - p1));
}

void buzzer_set_volume(int volume_percent) {
    if (volume_percent < 0) volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    s_vol = volume_percent;
    if (s_vol == 0) buzzer_off();
}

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
    xSemaphoreGive(s_mtx);
    __sync_synchronize();
}

void buzzer_play(const note_t *seq, int n) {
    if (!seq || n <= 0) return;
    if ((int)s_vol <= 0) return;
    playjob_t j;
    memset(&j, 0, sizeof j);
    j.type = JOB_MELODY;
    j.seq = seq;
    j.nseq = n;
    j.vol_override = -1;
    j.gain = 1.0f;
    enqueue_job(&j);
}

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
    j.eq = BUZZER_EQ_SPEECH;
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
    j.eq = (eq_mode == BUZZER_EQ_MIC) ? EQ_MIC : (eq_mode == BUZZER_EQ_SPEECH ? EQ_SPEECH : EQ_FLAT);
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
    static const note_t maxd[] = {
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 190}, {0, 30},
        {659, 120}, {659, 120}, {523, 140}, {494, 140}, {0, 45},
        {440, 130}, {440, 130}, {440, 130}, {0, 20}, {659, 220}, {0, 40},
        {659, 150}, {659, 150}, {523, 170}, {494, 170}, {440, 520},
    };
    static const note_t lap[] = {{988, 110}, {1319, 120}, {1568, 180}};
    switch (id) {
    case SND_CONFIRM: buzzer_play(confirm, 2); break;
    case SND_CALIB:   buzzer_play(calib, 4); break;
    case SND_FIX:     buzzer_play(fix, 3); break;
    case SND_MAX_DUDUDU: buzzer_play(maxd, (int)(sizeof(maxd) / sizeof(maxd[0]))); break;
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
