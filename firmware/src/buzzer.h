/* Audio output on GPIO42 (PIN_BEE, 6.0 SOUND net) through the NS8002 amp.
 *
 * Single PWM pin via LEDC low-speed timer1 / channel1 (backlight uses timer0).
 * Carrier: 10-bit @ 78.125 kHz (80 MHz / 1024) -> RC ~7.2 kHz filters carrier;
 * samples are updated at 8 kHz from an esp_timer callback (non-blocking task +
 * queue; main loop never busy-waits). Supports 20 kHz 8-bit speech_pcm,
 * 8/16 kHz 16-bit recordings (resampled), synthesized sine tones/melodies,
 * real 0..100 volume, EQ/limiter and soft fades. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint16_t freq; uint16_t ms; } note_t;   /* freq 0 = rest */

enum { BUZZER_EQ_SPEECH = 0, BUZZER_EQ_MIC = 1 };

typedef struct {
    bool busy;
    int type;              /* 1=pcm8 2=pcm16 3=tone 4=melody */
    int rate;              /* output/source rate */
    int samples;           /* output samples actually produced */
    int source_samples;
    int vol;               /* effective volume 0..100 */
    float gain;            /* combined gain */
    int max_update_us;     /* max ledc_set/update duty time */
    int max_late_us;       /* max callback lateness vs 125us grid */
    int late_count;        /* callbacks >1 ms late */
    int underrun;
    int clip_out;
    int peak;              /* output peak (16-bit) */
    float rms;
    uint32_t done_count;
} buzzer_stats_t;

void buzzer_init(void);
void buzzer_tone(int freq_hz, int volume_percent);       /* start continuous tone */
void buzzer_off(void);                                    /* fade out & idle */
void buzzer_set_volume(int volume_percent);              /* global volume 0..100 */
void buzzer_play(const note_t *seq, int n);              /* start a melody */
void buzzer_play_pcm8(const int8_t *pcm, int n, int rate_hz, float gain); /* async */
bool buzzer_play_pcm16(const int16_t *pcm, int n, int rate_hz, float gain,
                       int eq_mode, int min_vol);         /* async; min_vol 0=respect global */
void buzzer_play_tone_ms(int freq_hz, int ms, int volume_percent); /* async fixed tone */
void buzzer_set_mute_idle(int level);
int  buzzer_mute_idle(void);
void buzzer_update(void);                                /* kept for compatibility (no-op) */
bool buzzer_busy(void);
int  buzzer_task_prio(void);
void buzzer_get_stats(buzzer_stats_t *out);

enum { SND_CONFIRM, SND_CALIB, SND_FIX, SND_MAX_DUDUDU, SND_LAP };
void buzzer_play_id(int id);
void buzzer_play_id_force(int id);   /* ignores the settings volume */
