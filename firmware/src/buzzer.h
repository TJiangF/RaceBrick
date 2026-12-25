/* Passive buzzer / NS8002 amp input on GPIO42 (PIN_BEE, 6.0 SOUND net).
 * PWM frequency = pitch, 50 % duty carrier (gain is fixed by hardware).
 * On 6.0 the NS8002 SD pin is tied to GND (no MCU mute, PIN_MUTE = -1).
 * A tiny non-blocking sequencer plays short melodies; call buzzer_update()
 * every iteration of the main loop. */
#pragma once
#include <stdint.h>

typedef struct { uint16_t freq; uint16_t ms; } note_t;   /* freq 0 = rest */

void buzzer_init(void);
void buzzer_tone(int freq_hz, int volume_percent);       /* volume 0..100 */
void buzzer_off(void);
void buzzer_set_volume(int volume_percent);              /* global volume, 0 = mute */
void buzzer_play(const note_t *seq, int n);              /* start a melody */
void buzzer_play_pcm8(const int8_t *pcm, int n, int rate_hz, float gain);
void buzzer_set_mute_idle(int level);     /* bench: 1 = SD high when idle */
int  buzzer_mute_idle(void);
void buzzer_update(void);                                /* advance the melody */

enum { SND_CONFIRM, SND_CALIB, SND_FIX, SND_MAX_DUDUDU, SND_LAP };
void buzzer_play_id(int id);
void buzzer_play_id_force(int id);   /* ignores the settings volume */                             /* play a built-in effect */
