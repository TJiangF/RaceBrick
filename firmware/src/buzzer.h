/* Audio output on GPIO42 (PIN_BEE, 6.0 SOUND net) through the NS8002 amp.
 *
 * Single PWM pin via LEDC low-speed timer1 / channel1 (backlight uses timer0).
 * Carrier: 10-bit @ 78.125 kHz (80 MHz / 1024) -> RC ~7.2 kHz filters carrier;
 * samples are updated at 16 kHz from a GPTimer ISR (non-blocking audio_out task
 * + DRAM ring; main loop never busy-waits). Supports 20 kHz 8-bit speech_pcm,
 * 8 kHz MIC recordings (upsampled), synthesized tones/melodies, streaming
 * 16 kHz IMA ADPCM songs from external SD, real 0..100 volume, EQ/limiter and
 * soft fades. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct { uint16_t freq; uint16_t ms; } note_t;   /* freq 0 = rest */

enum { BUZZER_EQ_SPEECH = 0, BUZZER_EQ_MIC = 1, BUZZER_EQ_MUSIC = 2 };
/* Output transducer compensation: HEADPHONE keeps the original 10-bit PWM /
 * flat path; SPEAKER uses a 9-bit 156.25 kHz carrier + speaker-tuned DSP. */
enum { BUZZER_OUT_HEADPHONE = 0, BUZZER_OUT_SPEAKER = 1 };
enum { BUZZER_IDLE_QUIET = 0, BUZZER_IDLE_MID = 1, BUZZER_IDLE_FAST = 2 };

typedef struct {
    bool busy;
    int type;              /* 1=pcm8 2=pcm16 3=tone 4=melody 5=music stream */
    int rate;              /* output/source rate */
    int samples;           /* output samples actually produced */
    int source_samples;
    int vol;               /* effective volume 0..100 */
    float gain;            /* combined gain */
    int max_update_us;     /* max ledc_set/update duty time */
    int max_late_us;       /* max callback lateness vs OUT_RATE (62.5us) grid */
    int late_count;        /* callbacks >1 ms late */
    int underrun;
    int clip_out;
    int peak;              /* output peak (16-bit) */
    float rms;
    uint32_t done_count;
    /* MIC playback downward-expander stats (only for BUZZER_EQ_MIC PCM) */
    int gate_thr_db;       /* -38 for MIC, 0 = bypass */
    float gate_min_db;     /* deepest expander gain (dB, 0 = none) */
    float gate_below_pct;  /* % of samples below gate threshold */
} buzzer_stats_t;

typedef struct {
    int mode;              /* BUZZER_IDLE_* */
    int carrier_hz;        /* current LEDC timer1 frequency */
    int res_bits;          /* 10 (78.125 kHz) or 8 (312.5 kHz) */
    uint32_t duty;         /* logical duty in current resolution */
    uint32_t duty_raw;     /* raw 20-bit LEDC duty field */
    bool sig_out_en;       /* LEDC channel output enable */
    bool timer_running;    /* GPTimer sample ISR running */
    int stage;             /* 0 idle, 1 ramp-up, 2 active, 3 hold, 4 ramp-down */
    bool busy;
    int gpio_level;        /* readback of GPIO42 */
    int task_prio;
    int task_state;
} buzzer_idle_info_t;

void buzzer_init(void);
void buzzer_tone(int freq_hz, int volume_percent);       /* start continuous tone */
void buzzer_off(void);                                    /* fade out & idle */
void buzzer_set_volume(int volume_percent);              /* global volume 0..100 */
void buzzer_play(const note_t *seq, int n);              /* start a melody */
void buzzer_play_pcm8(const int8_t *pcm, int n, int rate_hz, float gain); /* async */
bool buzzer_play_pcm16(const int16_t *pcm, int n, int rate_hz, float gain,
                       int eq_mode, int min_vol);         /* async; min_vol 0=respect global */
/* Streaming song playback (decoded chunks from external SD; no full-song RAM). */
bool buzzer_play_music(void);
bool buzzer_music_stop(void);
bool buzzer_music_active(void);
uint32_t buzzer_music_position_ms(void);
void buzzer_play_tone_ms(int freq_hz, int ms, int volume_percent); /* async fixed tone */
void buzzer_set_mute_idle(int level);
int  buzzer_mute_idle(void);
void buzzer_update(void);                                /* kept for compatibility (no-op) */
bool buzzer_busy(void);
int  buzzer_task_prio(void);
void buzzer_get_stats(buzzer_stats_t *out);
/* Idle silence strategy: quiet = stop LEDC output (default), mid = 8-bit
 * 312.5 kHz 50% carrier, fast = 10-bit 78.125 kHz 50% carrier (old A/B). */
bool buzzer_set_idle_mode(int mode);
int  buzzer_idle_mode(void);
bool buzzer_set_output_mode(int mode);   /* HEADPHONE/SPEAKER, safe fade if playing */
int  buzzer_output_mode(void);
/* SPEAKER tuning profiles 0..3 = A ORIG / B CLEAN (default) / C RMS / D MAX.
 * Applies to the next playback job; HEADPHONE path is unchanged. */
int  buzzer_speaker_profile(void);
bool buzzer_set_speaker_profile(int profile);
const char *buzzer_speaker_profile_code(int profile);
const char *buzzer_speaker_profile_name(int profile);
void buzzer_get_idle_info(buzzer_idle_info_t *out);

enum { SND_CONFIRM, SND_CALIB, SND_FIX, SND_MAX_DUDUDU, SND_LAP };
void buzzer_play_id(int id);
void buzzer_play_id_force(int id);   /* ignores the settings volume */
