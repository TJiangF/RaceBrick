#include "audio.h"
#include "adc1.h"
#include "buzzer.h"
#include "config.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_adc/adc_continuous.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "audio";

/* ADC1 continuous stream: [MIC ch0, VBAT ch1] at 16 kHz aggregate = 8 kHz
 * per channel, 4-byte conversion results (type2: data[11:0], ch[15:12],
 * unit[16]). 256-byte frames = 32 MIC samples = 4 ms; ring keeps 32 ms while
 * the driver DMA holds five 4 ms frames so flash/NVS cache-off windows do not
 * drop samples. */
#define AUD_FRAME_BYTES     256
#define AUD_FRAME_RESULTS   (AUD_FRAME_BYTES / SOC_ADC_DIGI_DATA_BYTES_PER_CONV)
#define AUD_FRAME_PERIOD_US 4000
#define AUD_STORE_BYTES     2048    /* 8 frames = 32 ms ring slack */
#define AUD_SAMPLE_FREQ     16000   /* total: 8 kHz MIC + 8 kHz VBAT */
#define AUD_MIC_PER_FRAME   32
#define AUD_REC_CAP         (AUDIO_SAMPLE_RATE * AUDIO_MAX_REC_SEC) /* 80k samples */
#define AUD_TASK_STACK      6144
/* The UI main loop runs on CPU1 at priority 23 (ESP-IDF main task). A full
 * screen redraw can spin for 20-30 ms, so audio_in must outrank it or the
 * 32 ms ADC DMA ring overflows during toasts/overlays/MIC TEST updates. */
#define AUD_TASK_PRIO       24

#ifndef PIN_MIC_ADC
#define PIN_MIC_ADC 1
#endif
#ifndef PIN_VBAT_ADC
#define PIN_VBAT_ADC 2
#endif

#define AUD_MIC_CH   ADC_CHANNEL_0
#define AUD_BAT_CH   ADC_CHANNEL_1
#define AUD_ATTEN    ADC_ATTEN_DB_12

typedef struct {
    float b0, b1, b2, a1, a2;
    float x1, x2, y1, y2;
} bq_t;

static bq_t s_hp, s_lp;
static adc_continuous_handle_t s_adc;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_mtx;
static bool s_ready;
static bool s_inited;
static volatile bool s_running;

static int16_t *s_rec_buf;          /* PSRAM, AUD_REC_CAP samples */
static volatile bool s_recording;
static volatile bool s_rec_stop_req;
static volatile uint32_t s_rec_gen;
static uint32_t s_seen_rec_gen;
static volatile uint32_t s_rec_target;
static volatile uint32_t s_rec_wr;
static volatile bool s_rec_autoplay;
static volatile bool s_rec_is_test;

/* live recording accumulator (worker-owned) */
static uint32_t s_run_peak;
static double s_run_sumsq;
static uint32_t s_run_clip;
static volatile uint32_t s_live_wr;
static volatile int32_t s_live_peak;
static volatile float s_live_rms;

/* published last-recording stats */
static uint32_t s_last_rec_len;
static float s_last_rec_sec;
static int32_t s_last_rec_peak;
static float s_last_rec_rms;
static int32_t s_last_rec_clip;
static float s_last_rec_clip_pct;
static float s_last_rec_snr_db;
static int s_last_rec_dc_raw;
static uint32_t s_rec_done_seq;

/* filter / monitor state (worker-owned) */
static bool s_filt_init;
static float s_dc_raw;
static int16_t s_last_sample;
static uint32_t s_mic_total;
static uint32_t s_bad_results;
static volatile uint32_t s_pool_ovf;
static volatile uint32_t s_lost_samples;
static volatile uint32_t s_max_frame_late_us;
static volatile uint32_t s_max_proc_us;
static volatile uint32_t s_last_gap_us;
static volatile uint32_t s_reads;
static volatile uint32_t s_partial_reads;
static volatile uint32_t s_timeouts;
static volatile uint32_t s_max_read_us;
static int64_t s_t0_us;
static int64_t s_last_frame_us;

/* noise window (1 s) */
static double s_noise_sumsq;
static uint32_t s_noise_n;
static uint32_t s_noise_peak;
static volatile float s_noise_rms;
static volatile uint32_t s_noise_pub_peak;
static uint32_t s_warmup;

/* mic test workflow */
static volatile int s_test_phase;   /* audio_test_phase_t */
static volatile bool s_test_play_started;
static volatile float s_test_progress;
static char s_test_msg[64];

/* battery window (sample-count based: immune to drain-time/wall-clock jitter) */
#define AUD_BAT_SKIP_SAMPLES  256   /* 32 ms: flush stale backlog + RC settle */
#define AUD_BAT_WANT_SAMPLES  96    /* 12 ms average window */
static volatile bool s_bat_active;
static volatile uint32_t s_bat_skip;
static volatile uint32_t s_bat_want;
static volatile int32_t s_bat_sum;
static volatile uint32_t s_bat_cnt;

static inline int64_t now_us(void) { return esp_timer_get_time(); }

/* ---------------- biquads (RBJ cookbook) ---------------- */
static void bq_reset(bq_t *b) { memset(b, 0, sizeof *b); }

static void bq_hp_init(bq_t *b, float fs, float fc, float q) {
    float w0 = 2.0f * (float)M_PI * fc / fs;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * q);
    float a0 = 1.0f + alpha;
    b->b0 = ((1.0f + cw) * 0.5f) / a0;
    b->b1 = (-(1.0f + cw)) / a0;
    b->b2 = ((1.0f + cw) * 0.5f) / a0;
    b->a1 = (-2.0f * cw) / a0;
    b->a2 = (1.0f - alpha) / a0;
    b->x1 = b->x2 = b->y1 = b->y2 = 0;
}

static void bq_lp_init(bq_t *b, float fs, float fc, float q) {
    float w0 = 2.0f * (float)M_PI * fc / fs;
    float cw = cosf(w0), sw = sinf(w0);
    float alpha = sw / (2.0f * q);
    float a0 = 1.0f + alpha;
    b->b0 = ((1.0f - cw) * 0.5f) / a0;
    b->b1 = (1.0f - cw) / a0;
    b->b2 = ((1.0f - cw) * 0.5f) / a0;
    b->a1 = (-2.0f * cw) / a0;
    b->a2 = (1.0f - alpha) / a0;
    b->x1 = b->x2 = b->y1 = b->y2 = 0;
}

static inline float bq_run(bq_t *b, float x) {
    float y = b->b0 * x + b->b1 * b->x1 + b->b2 * b->x2 - b->a1 * b->y1 - b->a2 * b->y2;
    b->x2 = b->x1; b->x1 = x;
    b->y2 = b->y1; b->y1 = y;
    return y;
}

/* ---------------- ADC continuous callbacks ---------------- */
static bool IRAM_ATTR on_pool_ovf(adc_continuous_handle_t h,
                                  const adc_continuous_evt_data_t *edata,
                                  void *user_data) {
    (void)h; (void)edata; (void)user_data;
    s_pool_ovf++;
    s_lost_samples += AUD_MIC_PER_FRAME;
    return false;
}

static void publish_noise_window(void) {
    if (s_noise_n > 0) {
        float rms = (float)sqrt(s_noise_sumsq / (double)s_noise_n);
        s_noise_rms = rms;
        s_noise_pub_peak = s_noise_peak;
    }
    s_noise_sumsq = 0;
    s_noise_n = 0;
    s_noise_peak = 0;
}

static void publish_rec_live(uint32_t wr, uint32_t peak, double sumsq) {
    s_live_wr = wr;
    s_live_peak = (int32_t)peak;
    if (wr > 0) s_live_rms = (float)sqrt(sumsq / (double)wr);
}

static void finish_recording(void) {
    int16_t *buf = s_rec_buf;
    uint32_t n = s_rec_wr;
    uint32_t peak = s_run_peak;
    double sumsq = s_run_sumsq;
    uint32_t clip = s_run_clip;
    bool autoplay = s_rec_autoplay;
    bool is_test = s_rec_is_test;
    double noise = s_noise_rms;
    float rms = n ? (float)sqrt(sumsq / (double)n) : 0.0f;
    float clip_pct = n ? (100.0f * (float)clip / (float)n) : 0.0f;
    float snr = 0.0f;
    if (n && noise > 0.5f) {
        float r = rms / (float)noise;
        if (r > 1e-6f) snr = 20.0f * log10f(r);
    }
    int dc_raw = (int)s_dc_raw;

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_recording = false;
    s_rec_autoplay = false;
    s_rec_is_test = false;
    s_rec_stop_req = false;
    s_last_rec_len = n;
    s_last_rec_sec = (float)n / (float)AUDIO_SAMPLE_RATE;
    s_last_rec_peak = (int32_t)peak;
    s_last_rec_rms = rms;
    s_last_rec_clip = (int32_t)clip;
    s_last_rec_clip_pct = clip_pct;
    s_last_rec_snr_db = snr;
    s_last_rec_dc_raw = dc_raw;
    s_rec_done_seq++;
    xSemaphoreGive(s_mtx);

    publish_rec_live(n, peak, sumsq);
    ESP_LOGI(TAG, "rec done n=%u %.2fs peak=%u rms=%.1f clip=%u(%.2f%%) snr=%.1fdB dc_raw=%d",
             (unsigned)n, (double)s_last_rec_sec, (unsigned)peak, (double)rms,
             (unsigned)clip, (double)clip_pct, (double)snr, dc_raw);

    if (is_test) {
        if (n < 8) {
            s_test_phase = AUDIO_TEST_FAIL;
            s_test_play_started = false;
            snprintf(s_test_msg, sizeof s_test_msg, "NO SAMPLES");
            return;
        }
        float gp = 0.78f * 32767.0f / (peak > 1 ? (float)peak : 1.0f);
        float gr = 0.16f * 32767.0f / (rms > 1.0f ? rms : 1.0f);
        float g = gp < gr ? gp : gr;
        if (g > 32.0f) g = 32.0f;
        if (g < 0.25f) g = 0.25f;
        if (!buzzer_play_pcm16(buf, (int)n, AUDIO_SAMPLE_RATE, g,
                               BUZZER_EQ_MIC, 60)) {
            s_test_phase = AUDIO_TEST_FAIL;
            s_test_play_started = false;
            snprintf(s_test_msg, sizeof s_test_msg, "PLAY FAIL");
        } else {
            s_test_play_started = true;
            s_test_phase = AUDIO_TEST_PLAY;
            snprintf(s_test_msg, sizeof s_test_msg, "PLAY %.1fx", (double)g);
        }
    } else if (autoplay) {
        float gp = 0.78f * 32767.0f / (peak > 1 ? (float)peak : 1.0f);
        float gr = 0.16f * 32767.0f / (rms > 1.0f ? rms : 1.0f);
        float g = gp < gr ? gp : gr;
        if (g > 32.0f) g = 32.0f;
        if (g < 0.25f) g = 0.25f;
        if (!buzzer_play_pcm16(buf, (int)n, AUDIO_SAMPLE_RATE, g,
                               BUZZER_EQ_MIC, 60)) {
            ESP_LOGW(TAG, "auto play failed");
        }
    }
}

static void process_mic_sample(int raw, int64_t ts) {
    if (!s_filt_init) {
        s_filt_init = true;
        s_dc_raw = (float)raw;
        s_hp.x1 = s_hp.x2 = (float)raw;
        s_hp.y1 = s_hp.y2 = 0;
        s_last_frame_us = ts;
    }
    s_dc_raw += ((float)raw - s_dc_raw) * 0.0005f;
    float y = bq_run(&s_hp, (float)raw);
    y = bq_run(&s_lp, y);
    float scaled = y * 16.0f;
    if (scaled > 32767.0f) scaled = 32767.0f;
    if (scaled < -32768.0f) scaled = -32768.0f;
    int16_t s16 = (int16_t)(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    s_last_sample = s16;
    s_warmup++;
    if (s_warmup < 400) return;      /* ~50 ms filter settle */

    s_mic_total++;

    /* noise/peak window (always running when idle) */
    float f = (float)s16;
    s_noise_sumsq += (double)(f * f);
    uint32_t ap = (uint32_t)(s16 < 0 ? -(int32_t)s16 : (int32_t)s16);
    if (ap > s_noise_peak) s_noise_peak = ap;
    s_noise_n++;
    if (s_noise_n >= AUDIO_SAMPLE_RATE) publish_noise_window();

    /* recording */
    if (s_recording) {
        if (s_seen_rec_gen != s_rec_gen) {
            /* start requested since last sample */
            s_seen_rec_gen = s_rec_gen;
            s_run_peak = 0;
            s_run_sumsq = 0;
            s_run_clip = 0;
            s_rec_wr = 0;
        }
        uint32_t wr = s_rec_wr;
        if (wr < AUD_REC_CAP) {
            s_rec_buf[wr++] = s16;
            s_rec_wr = wr;
        }
        uint32_t abs16 = (uint32_t)(s16 < 0 ? -(int32_t)s16 : (int32_t)s16);
        if (abs16 > s_run_peak) s_run_peak = abs16;
        s_run_sumsq += (double)(f * f);
        if (raw <= 12 || raw >= 4083 || abs16 >= 32760) s_run_clip++;
        if (wr >= s_rec_target || s_rec_stop_req) {
            finish_recording();
        } else if ((wr & 63u) == 0) {
            publish_rec_live(wr, s_run_peak, s_run_sumsq);
        }
    } else if (s_seen_rec_gen != s_rec_gen) {
        s_seen_rec_gen = s_rec_gen;
        s_rec_wr = 0;
    }
}

static void process_bat_sample(int raw, int64_t ts) {
    (void)ts;
    if (!s_bat_active) return;
    if (s_bat_skip > 0) {
        s_bat_skip--;
        return;
    }
    if (s_bat_cnt < s_bat_want) {
        s_bat_sum += raw;
        s_bat_cnt++;
        if (s_bat_cnt >= s_bat_want) s_bat_active = false;
    }
}

static void audio_task(void *arg) {
    (void)arg;
    uint8_t frame[AUD_FRAME_BYTES];
    ESP_LOGI(TAG, "ADC continuous task up (frame=%d B, %d results, prio=%u core=%d, stack PSRAM)",
             AUD_FRAME_BYTES, AUD_FRAME_RESULTS, (unsigned)uxTaskPriorityGet(NULL),
             (int)xPortGetCoreID());
    while (s_running) {
        uint32_t out_len = 0;
        int64_t r0 = now_us();
        esp_err_t err = adc_continuous_read(s_adc, frame, sizeof frame, &out_len, 100);
        int64_t ts = now_us();
        uint32_t rus = (uint32_t)(ts - r0);
        if (rus > s_max_read_us) s_max_read_us = rus;
        if (err == ESP_ERR_TIMEOUT) { s_timeouts++; continue; }
        if (err != ESP_OK) {
            s_bad_results++;
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        if (out_len == 0 || (out_len % SOC_ADC_DIGI_DATA_BYTES_PER_CONV) != 0) {
            s_bad_results++;
            continue;
        }
        s_reads++;
        if (out_len < AUD_FRAME_BYTES) s_partial_reads++;
        if (s_last_frame_us) {
            int64_t gap = ts - s_last_frame_us;
            s_last_gap_us = (uint32_t)gap;
            int64_t late = gap - AUD_FRAME_PERIOD_US;
            if (late > 0 && (uint32_t)late > s_max_frame_late_us)
                s_max_frame_late_us = (uint32_t)late;
        }
        s_last_frame_us = ts;
        int nres = (int)(out_len / SOC_ADC_DIGI_DATA_BYTES_PER_CONV);
        for (int i = 0; i < nres; i++) {
            adc_digi_output_data_t d;
            memcpy(&d.val, frame + i * SOC_ADC_DIGI_DATA_BYTES_PER_CONV, 4);
            int unit = d.type2.unit;
            int ch = d.type2.channel;
            int raw = d.type2.data;
            if (unit != 0 || ch > 1) { s_bad_results++; continue; }
            if (ch == 0) process_mic_sample(raw, ts);
            else process_bat_sample(raw, ts);
        }
        uint32_t proc = (uint32_t)(now_us() - ts);
        if (proc > s_max_proc_us) s_max_proc_us = proc;
    }
    vTaskDelete(NULL);
}

/* ---------------- public API ---------------- */

bool audio_ready(void) { return s_ready; }

void audio_init(void) {
    if (s_inited) return;
    s_inited = true;
    size_t m0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_mtx = xSemaphoreCreateMutex();
    bq_reset(&s_hp);
    bq_reset(&s_lp);
    /* MIC analog path is ~150 Hz..3.6 kHz; remove DC/rumble and out-of-band
     * noise before storing/playing speech at 8 kHz. */
    bq_hp_init(&s_hp, (float)AUDIO_SAMPLE_RATE, 100.0f, 0.7071f);
    bq_lp_init(&s_lp, (float)AUDIO_SAMPLE_RATE, 3400.0f, 0.7071f);

    s_rec_buf = (int16_t *)heap_caps_malloc((size_t)AUD_REC_CAP * sizeof(int16_t),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mtx || !s_rec_buf) {
        ESP_LOGE(TAG, "init alloc failed (mtx=%p rec=%p)", s_mtx, s_rec_buf);
        return;
    }

    adc_continuous_handle_cfg_t hcfg = {
        .max_store_buf_size = AUD_STORE_BYTES,
        .conv_frame_size = AUD_FRAME_BYTES,
        .flags.flush_pool = 0,
    };
    esp_err_t err = adc_continuous_new_handle(&hcfg, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_new_handle failed: %s", esp_err_to_name(err));
        s_adc = NULL;
        return;
    }
    adc_digi_pattern_config_t pat[2] = {
        { .atten = AUD_ATTEN, .channel = AUD_MIC_CH, .unit = ADC_UNIT_1,
          .bit_width = ADC_BITWIDTH_12 },
        { .atten = AUD_ATTEN, .channel = AUD_BAT_CH, .unit = ADC_UNIT_1,
          .bit_width = ADC_BITWIDTH_12 },
    };
    adc_continuous_config_t ccfg = {
        .pattern_num = 2,
        .adc_pattern = pat,
        .sample_freq_hz = AUD_SAMPLE_FREQ,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE2,
    };
    err = adc_continuous_config(s_adc, &ccfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_config failed: %s", esp_err_to_name(err));
        adc_continuous_deinit(s_adc);
        s_adc = NULL;
        return;
    }
    adc_continuous_evt_cbs_t cbs = { .on_pool_ovf = on_pool_ovf };
    adc_continuous_register_event_callbacks(s_adc, &cbs, NULL);
    err = adc_continuous_start(s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "adc_continuous_start failed: %s", esp_err_to_name(err));
        adc_continuous_deinit(s_adc);
        s_adc = NULL;
        return;
    }
    s_t0_us = now_us();
    s_running = true;
    /* Pin to CPU1 (UI core): CPU0 is shared with high-priority WiFi/BLE/4G
     * tasks; priority 15 preempts the UI only for a few microseconds per 4 ms
     * frame and guarantees the 2 KB DMA ring never overflows. */
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(audio_task, "audio_in",
                                                    AUD_TASK_STACK, NULL,
                                                    AUD_TASK_PRIO, &s_task, 1,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        ok = xTaskCreatePinnedToCore(audio_task, "audio_in", AUD_TASK_STACK,
                                     NULL, AUD_TASK_PRIO, &s_task, 1);
    }
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "audio task create failed");
        adc_continuous_stop(s_adc);
        adc_continuous_deinit(s_adc);
        s_adc = NULL;
        s_running = false;
        return;
    }
    s_ready = true;
    size_t m1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t p1 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "audio ready: MIC=GPIO%d/ADC1_CH0 VBAT=GPIO%d/ADC1_CH1 8kHz/ch "
                  "frame=%dB rec_buf=%uKB PSRAM (int -%d B, psram -%d B)",
             PIN_MIC_ADC, PIN_VBAT_ADC, AUD_FRAME_BYTES,
             (unsigned)(AUD_REC_CAP * 2 / 1024),
             (int)(m0 - m1), (int)(p0 - p1));
}

int audio_mic_read_raw(int samples) {
    (void)samples;
    if (!s_ready) return -1;
    return (int)(s_dc_raw + 0.5f);
}

int audio_mic_read_mv(int samples) {
    int raw = audio_mic_read_raw(samples);
    if (raw < 0) return -1;
    int mv = 0;
    if (!board_adc1_raw_to_mv(AUD_ATTEN, raw, &mv)) return -1;
    return mv;
}

int audio_mic_test_phase(void) {
    int ph = s_test_phase;
    if (ph == AUDIO_TEST_PLAY && s_test_play_started && !buzzer_busy()) {
        s_test_play_started = false;
        s_test_phase = AUDIO_TEST_DONE;
        s_test_progress = 1.0f;
        snprintf(s_test_msg, sizeof s_test_msg, "DONE");
        ph = AUDIO_TEST_DONE;
    }
    return ph;
}

float audio_mic_test_progress(void) {
    int ph = audio_mic_test_phase();
    if (ph == AUDIO_TEST_REC) {
        uint32_t tgt = s_rec_target;
        uint32_t wr = s_live_wr;
        if (tgt == 0) return 0.0f;
        float p = (float)wr / (float)tgt;
        if (p > 1.0f) p = 1.0f;
        return p;
    }
    if (ph == AUDIO_TEST_PLAY || ph == AUDIO_TEST_DONE) return 1.0f;
    return 0.0f;
}

const char *audio_mic_test_msg(void) { return s_test_msg; }

static bool start_rec_internal(float seconds, bool autoplay, bool is_test) {
    if (!s_ready) return false;
    if (seconds < 0.1f) seconds = 0.1f;
    if (seconds > (float)AUDIO_MAX_REC_SEC) seconds = (float)AUDIO_MAX_REC_SEC;
    if (s_recording) return false;
    if (buzzer_busy()) return false;
    if (is_test) {
        int ph = audio_mic_test_phase();
        if (ph == AUDIO_TEST_REC || ph == AUDIO_TEST_PLAY) return false;
    }
    uint32_t tgt = (uint32_t)(seconds * (float)AUDIO_SAMPLE_RATE + 0.5f);
    if (tgt < 8) tgt = 8;
    if (tgt > AUD_REC_CAP) tgt = AUD_REC_CAP;

    xSemaphoreTake(s_mtx, portMAX_DELAY);
    s_rec_target = tgt;
    s_rec_wr = 0;
    s_rec_stop_req = false;
    s_rec_autoplay = autoplay;
    s_rec_is_test = is_test;
    s_run_peak = 0;
    s_run_sumsq = 0;
    s_run_clip = 0;
    s_live_wr = 0;
    s_live_peak = 0;
    s_live_rms = 0;
    if (is_test) {
        s_test_phase = AUDIO_TEST_REC;
        s_test_play_started = false;
        s_test_progress = 0.0f;
        snprintf(s_test_msg, sizeof s_test_msg, "REC");
    } else if (!autoplay) {
        s_test_phase = AUDIO_TEST_IDLE;
        s_test_play_started = false;
        s_test_msg[0] = 0;
    }
    s_rec_gen++;
    s_recording = true;
    xSemaphoreGive(s_mtx);
    ESP_LOGI(TAG, "%s start %.2fs (%u samples) autoplay=%d",
             is_test ? "MIC TEST" : "REC", (double)seconds, (unsigned)tgt,
             autoplay ? 1 : 0);
    return true;
}

bool audio_record_start(float seconds) {
    return start_rec_internal(seconds, false, false);
}

bool audio_mic_test_start(float seconds) {
    if (!s_ready) return false;
    if (!start_rec_internal(seconds, true, true)) return false;
    s_test_progress = 0.0f;
    return true;
}

bool audio_record_stop(void) {
    if (!s_recording) return false;
    s_rec_stop_req = true;
    return true;
}

bool audio_is_recording(void) { return s_recording; }
bool audio_has_recording(void) { return s_last_rec_len > 8; }
float audio_last_rec_seconds(void) { return s_last_rec_sec; }

int audio_rec_dump(int offset, int count, int16_t *out) {
    if (!out || count <= 0) return 0;
    uint32_t len = s_last_rec_len;
    if (s_recording) len = s_rec_wr;
    if (offset < 0) offset = 0;
    if ((uint32_t)offset >= len) return 0;
    int n = count;
    if ((uint32_t)(offset + n) > len) n = (int)(len - (uint32_t)offset);
    for (int i = 0; i < n; i++) out[i] = s_rec_buf[offset + i];
    return n;
}

static float compute_auto_gain(float peak, float rms, float mult) {
    if (peak < 1.0f) peak = 1.0f;
    if (rms < 1.0f) rms = 1.0f;
    float gp = 0.78f * 32767.0f / peak;
    float gr = 0.16f * 32767.0f / rms;
    float g = gp < gr ? gp : gr;
    g *= mult;
    if (g > 32.0f) g = 32.0f;
    if (g < 0.1f) g = 0.1f;
    return g;
}

bool audio_play_last(float gain_mult, int min_volume) {
    if (!s_ready || s_recording || !audio_has_recording()) return false;
    if (buzzer_busy()) return false;
    if (gain_mult <= 0.0f) gain_mult = 1.0f;
    float g = compute_auto_gain((float)s_last_rec_peak, s_last_rec_rms, gain_mult);
    bool ok = buzzer_play_pcm16(s_rec_buf, (int)s_last_rec_len, AUDIO_SAMPLE_RATE,
                                g, BUZZER_EQ_MIC, min_volume);
    ESP_LOGI(TAG, "play last %u samples %.2fs auto_gain=%.2fx min_vol=%d ok=%d",
             (unsigned)s_last_rec_len, (double)s_last_rec_sec, (double)g,
             min_volume, ok ? 1 : 0);
    return ok;
}

void audio_bat_window_start(int64_t t0_us) {
    (void)t0_us;
    s_bat_active = false;
    __sync_synchronize();
    s_bat_sum = 0;
    s_bat_cnt = 0;
    s_bat_skip = AUD_BAT_SKIP_SAMPLES;
    s_bat_want = AUD_BAT_WANT_SAMPLES;
    __sync_synchronize();
    s_bat_active = true;
}

int audio_bat_window_end(int *avg_raw) {
    s_bat_active = false;
    __sync_synchronize();
    uint32_t n = s_bat_cnt;
    if (n > AUD_BAT_WANT_SAMPLES) n = AUD_BAT_WANT_SAMPLES;
    int32_t sum = s_bat_sum;
    if (n > 0 && avg_raw) *avg_raw = (int)(sum / (int32_t)n);
    return (int)n;
}

void audio_get_stats(audio_stats_t *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->ready = s_ready;
    out->sample_rate = AUDIO_SAMPLE_RATE;
    audio_mic_test_phase();
    out->test_phase = s_test_phase;
    out->test_progress = audio_mic_test_progress();
    snprintf(out->msg, sizeof out->msg, "%s", s_test_msg);

    if (!s_ready) return;
    int64_t elapsed = now_us() - s_t0_us;
    out->measured_rate = elapsed > 100000 ? (float)s_mic_total * 1000000.0f / (float)elapsed : 0.0f;
    out->dc_raw = (int)(s_dc_raw + 0.5f);
    int mv = 0;
    if (board_adc1_raw_to_mv(AUD_ATTEN, out->dc_raw, &mv)) out->dc_mv = mv;
    int rec_mv = 0;
    if (s_last_rec_len > 0 && board_adc1_raw_to_mv(AUD_ATTEN, s_last_rec_dc_raw, &rec_mv))
        out->rec_dc_mv = rec_mv;
    out->noise_rms = s_noise_rms;
    out->noise_peak = (float)s_noise_pub_peak;
    out->samples = s_mic_total;
    out->pool_ovf = s_pool_ovf;
    out->lost_samples = s_lost_samples;
    out->bad_results = s_bad_results;
    out->max_frame_late_us = s_max_frame_late_us;
    out->max_proc_us = s_max_proc_us;
    out->last_gap_us = s_last_gap_us;
    out->reads = s_reads;
    out->partial_reads = s_partial_reads;
    out->timeouts = s_timeouts;
    out->max_read_us = s_max_read_us;
    out->task_prio = s_task ? (int)uxTaskPriorityGet(s_task) : -1;
    out->main_prio = (int)uxTaskPriorityGet(NULL);
    out->last_sample = s_last_sample;

    out->recording = s_recording;
    uint32_t tgt = s_rec_target;
    if (s_recording) {
        out->rec_samples = s_live_wr;
        out->rec_sec = (float)s_live_wr / (float)AUDIO_SAMPLE_RATE;
        out->rec_progress = tgt ? (float)s_live_wr / (float)tgt : 0.0f;
        out->rec_peak = s_live_peak;
        out->rec_rms = s_live_rms;
        out->rec_clip_count = (int32_t)s_run_clip;   /* approximate live */
    } else {
        out->rec_samples = s_last_rec_len;
        out->rec_sec = s_last_rec_sec;
        out->rec_progress = (s_last_rec_len > 0) ? 1.0f : 0.0f;
        out->rec_peak = s_last_rec_peak;
        out->rec_rms = s_last_rec_rms;
        out->rec_clip_count = s_last_rec_clip;
        out->rec_clip_pct = s_last_rec_clip_pct;
        out->rec_snr_db = s_last_rec_snr_db;
    }
    (void)s_rec_done_seq;
}
