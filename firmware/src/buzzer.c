#include "buzzer.h"
#include "config.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

/* LEDC timer/channel 1 (the backlight uses timer/channel 0). */
#define BEE_MODE  LEDC_LOW_SPEED_MODE
#define BEE_TIMER LEDC_TIMER_1
#define BEE_CHAN  LEDC_CHANNEL_1
#define BEE_RES   LEDC_TIMER_10_BIT
/* Idle PWM: ultrasonic and DC-free, so the amp can stay biased without the
 * speaker whistling or heating up. */
#define BEE_IDLE_HZ 40000
#define BEE_DUTY_50 512

/* NS8002 SD pin (legacy 4.0): high = shutdown, low = amplifier on. On the
 * 6.0 board SD is tied to GND (amp always enabled) and PIN_MUTE is -1, so the
 * mute GPIO is skipped; the idle ultrasonic PWM keeps the speaker silent.
 * s_mute_idle_level is still kept as a logical value for the bench console. */
static int s_mute_idle_level = 1;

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

void buzzer_init(void) {
#if PIN_MUTE >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_MUTE,
        .mode = GPIO_MODE_INPUT_OUTPUT,   /* input buffer on: level can be read back */
    };
    gpio_config(&io);
#endif
    amp_enable(false);

    ledc_timer_config_t t = {
        .speed_mode = BEE_MODE,
        .duty_resolution = BEE_RES,
        .timer_num = BEE_TIMER,
        .freq_hz = 4000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&t);

    ledc_channel_config_t c = {
        .gpio_num = PIN_BEE,
        .speed_mode = BEE_MODE,
        .channel = BEE_CHAN,
        .timer_sel = BEE_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&c);
    buzzer_off();
}

void buzzer_tone(int freq_hz, int volume_percent) {
    if (volume_percent < 0) volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    if (volume_percent == 0) { buzzer_off(); return; }
    if (freq_hz > 0) ledc_set_freq(BEE_MODE, BEE_TIMER, freq_hz);
    /* NS8002 has an analog input: any duty other than 50 % puts a DC
     * component on the speaker (it heats up and stays silent). The PWM
     * therefore stays symmetric and the gain is set by the external
     * resistors - software volume is on/off only. */
    ledc_set_duty(BEE_MODE, BEE_CHAN, BEE_DUTY_50);
    ledc_update_duty(BEE_MODE, BEE_CHAN);
    amp_enable(true);
}

/* Play signed 8-bit PCM through the amp: fixed carrier, duty = sample.
 * The carrier sits far above the sample rate so the modulation does not alias,
 * and well above the amp input RC corner so it is filtered away. */
void buzzer_play_pcm8(const int8_t *pcm, int n, int rate_hz, float gain) {
    if (!pcm || n <= 0 || rate_hz <= 0) return;
    if (gain < 0.05f) gain = 0.05f;
    if (gain > 1.0f) gain = 1.0f;
    ledc_set_freq(BEE_MODE, BEE_TIMER, 64000);
    ledc_set_duty(BEE_MODE, BEE_CHAN, BEE_DUTY_50);
    ledc_update_duty(BEE_MODE, BEE_CHAN);
    amp_enable(true);
    int64_t t0 = esp_timer_get_time();
    int64_t max_upd = 0, max_late = 0;
    for (int i = 0; i < n; i++) {
        int32_t duty = 512 + (int32_t)((float)pcm[i] * 4.0f * gain);
        if (duty < 0) duty = 0;
        if (duty > 1023) duty = 1023;
        int64_t target = t0 + (int64_t)i * 1000000 / rate_hz;
        while (esp_timer_get_time() < target) { }
        int64_t ta = esp_timer_get_time();
        /* NB: ledc_set_duty_and_update() needs the LEDC fade service installed
         * (ledc_fade_func_install) - without it every call logs an error and
         * the duty is never applied, which floods the UART and trips the task
         * watchdog. Keep the plain two-step path. */
        ledc_set_duty(BEE_MODE, BEE_CHAN, (uint32_t)duty);
        ledc_update_duty(BEE_MODE, BEE_CHAN);
        int64_t tb = esp_timer_get_time();
        if (tb - ta > max_upd) max_upd = tb - ta;
        if (tb - target > max_late) max_late = tb - target;
    }
    buzzer_off();
    ESP_LOGI("buzzer", "pcm done: n=%d rate=%d period=%dus max_update=%lldus max_late=%lldus",
             n, rate_hz, 1000000 / rate_hz, (long long)max_upd, (long long)max_late);
}

void buzzer_off(void) {
    /* Park the input at mid-rail on an ultrasonic carrier (inaudible, no DC),
     * then shut the amplifier down. */
    ledc_set_freq(BEE_MODE, BEE_TIMER, BEE_IDLE_HZ);
    ledc_set_duty(BEE_MODE, BEE_CHAN, BEE_DUTY_50);
    ledc_update_duty(BEE_MODE, BEE_CHAN);
    amp_enable(false);
}

/* ---- non-blocking melody sequencer ---- */
static int  s_vol = 60;              /* global volume 0..100 */
static const note_t *s_seq = 0;
static int  s_n = 0, s_i = 0;
static int64_t s_next = 0;
static bool s_active = false;
static bool s_force_volume = false;
static bool s_force_starting = false;
static int  s_force_restore = 60;

void buzzer_set_volume(int volume_percent) {
    if (volume_percent < 0) volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    s_vol = volume_percent;
    if (s_vol == 0) buzzer_off();
}

void buzzer_play(const note_t *seq, int n) {
    if (n <= 0 || !s_vol) return;
    if (s_force_volume && !s_force_starting) return;
    s_seq = seq; s_n = n; s_i = 0; s_active = true;
    if (seq[0].freq == 0) buzzer_off(); else buzzer_tone(seq[0].freq, s_vol);
    s_next = esp_timer_get_time() + (int64_t)seq[0].ms * 1000;
}

void buzzer_update(void) {
    if (!s_active) return;
    int64_t now = esp_timer_get_time();
    if (now < s_next) return;
    s_i++;
    if (s_i >= s_n) {
        if (s_force_volume) s_vol = s_force_restore;
        s_active = false;
        s_force_volume = false;
        buzzer_off();
        return;
    }
    int vol = s_force_volume ? 100 : s_vol;
    if (s_seq[s_i].freq == 0) buzzer_off(); else buzzer_tone(s_seq[s_i].freq, vol);
    s_next = now + (int64_t)s_seq[s_i].ms * 1000;
}

void buzzer_play_id(int id) {
    static const note_t confirm[] = {{880, 70}, {1175, 130}};                    /* rising prompt */
    static const note_t calib[]   = {{523, 90}, {659, 90}, {784, 90}, {1047, 170}}; /* C-E-G-C */
    static const note_t fix[]     = {{784, 80}, {988, 80}, {1319, 180}};         /* G-B-E */
    /* Full "Tu-tu-tu-du, Max Verstappen" phrase from the published intro tab:
     * A4 A4 A4 E5, E5 E5 C5 B4. The intro riff is repeated; this is the
     * complete six-pass buzzer arrangement, played slower than the song. */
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
    switch (id) {
    case SND_CONFIRM: buzzer_play(confirm, 2); break;
    case SND_CALIB:   buzzer_play(calib, 4); break;
    case SND_FIX:     buzzer_play(fix, 3); break;
    case SND_MAX_DUDUDU: buzzer_play(maxd, (int)(sizeof(maxd) / sizeof(maxd[0]))); break;
    case SND_LAP: {
        static const note_t lap[] = {{988, 110}, {1319, 120}, {1568, 180}};
        buzzer_play(lap, (int)(sizeof(lap) / sizeof(lap[0])));
        break;
    }
    }
}

void buzzer_play_id_force(int id) {
    if (!s_force_volume) s_force_restore = s_vol;
    s_force_volume = true;
    s_force_starting = true;
    s_vol = 100;
    buzzer_play_id(id);
    s_force_starting = false;
}
