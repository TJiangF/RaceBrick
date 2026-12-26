/* Continuous microphone capture / recording engine for RaceBrick 6.0.
 *
 * Hardware: MIC_ADC = GPIO1 / ADC1_CH0, biased at ~0.825V by the LM358
 * preamp (21x, ~150 Hz..3.6 kHz). Battery sense (GPIO2 / ADC1_CH1) shares
 * ADC1. One ADC continuous DMA stream samples both channels (8 kHz each) so
 * battery reads never block the main loop and recording never stops for a
 * battery sample. Recording buffers live in PSRAM.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_SAMPLE_RATE 8000
#define AUDIO_MAX_REC_SEC 10
#define AUDIO_DEFAULT_REC_SEC 5
#define AUDIO_MIC_TEST_SEC 5

typedef enum {
    AUDIO_TEST_IDLE = 0,
    AUDIO_TEST_REC = 1,
    AUDIO_TEST_PLAY = 2,
    AUDIO_TEST_DONE = 3,
    AUDIO_TEST_FAIL = 4,
} audio_test_phase_t;

typedef struct {
    bool ready;
    int sample_rate;         /* nominal 8000 */
    float measured_rate;     /* measured since audio_init */
    int dc_raw;              /* slow raw average (12-bit) */
    int dc_mv;               /* calibrated pin voltage */
    float noise_rms;         /* last 1 s window after DC/highpass/LP, 16-bit LSB */
    float noise_peak;        /* last 1 s window peak, 16-bit LSB */
    uint32_t samples;        /* total MIC samples processed */
    uint32_t lost_samples;   /* estimated lost MIC samples */
    uint32_t pool_ovf;       /* ADC DMA ring overflows */
    uint32_t bad_results;
    uint32_t max_frame_late_us;
    uint32_t max_proc_us;
    uint32_t last_gap_us;
    uint32_t reads;
    uint32_t partial_reads;
    uint32_t timeouts;
    uint32_t max_read_us;
    int task_prio;
    int main_prio;
    int16_t last_sample;
    /* recording snapshot */
    bool recording;
    float rec_sec;           /* current elapsed / last duration */
    float rec_progress;      /* 0..1 */
    uint32_t rec_samples;
    int32_t rec_peak;        /* 16-bit LSB */
    float rec_rms;
    int32_t rec_clip_count;
    float rec_clip_pct;
    float rec_snr_db;
    int rec_dc_mv;
    /* MIC TEST workflow */
    int test_phase;          /* audio_test_phase_t */
    float test_progress;
    char msg[64];
} audio_stats_t;

void audio_init(void);
bool audio_ready(void);

void audio_get_stats(audio_stats_t *out);
int  audio_mic_read_raw(int samples);  /* latest DC raw count (compat mic.c) */
int  audio_mic_read_mv(int samples);   /* latest DC pin mV (compat mic.c) */

/* Async recording into PSRAM (seconds clamped 0.1..10). Rejects while another
 * recording or playback is active. Completion is polled via audio_get_stats. */
bool audio_record_start(float seconds);
bool audio_record_stop(void);
bool audio_is_recording(void);
bool audio_has_recording(void);
float audio_last_rec_seconds(void);
int audio_rec_dump(int offset, int count, int16_t *out);

/* Play the latest recording asynchronously through buzzer/audio output.
 * gain_mult scales the auto-normalization gain; min_volume keeps MIC test
 * audible when the stored SOUND volume is 0 (0 = respect volume exactly). */
bool audio_play_last(float gain_mult, int min_volume);

/* UI MIC TEST: record seconds then automatically replay. Phase transitions:
 * IDLE -> REC -> PLAY -> DONE/FAIL. */
bool audio_mic_test_start(float seconds);
int  audio_mic_test_phase(void);
float audio_mic_test_progress(void);
const char *audio_mic_test_msg(void);

/* ADC1 battery capture cooperating with the continuous stream. Main turns
 * VBAT_EN high and starts a window; the worker accumulates VBAT samples after
 * 4 ms divider settling; end returns the average raw count without blocking. */
void audio_bat_window_start(int64_t t0_us);
int  audio_bat_window_end(int *avg_raw);   /* returns sample count (0 = none) */

#ifdef __cplusplus
}
#endif
