#include "input.h"
#include "config.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_log.h"

#ifndef ENC_EDGES_PER_DETENT
#define ENC_EDGES_PER_DETENT 4
#endif
#ifndef ENC_EDGES_LEGACY
#define ENC_EDGES_LEGACY 2
#endif
#ifndef ENC_AUTO_SETTLE_MS
#define ENC_AUTO_SETTLE_MS 100
#endif
#ifndef ENC_DIR
#define ENC_DIR 1
#endif

#define ENC_SETTLE_US ((int64_t)ENC_AUTO_SETTLE_MS * 1000)

typedef struct {
    bool  down;
    float t0;
    bool  longFired;
    float nextRepeat;
    /* PUSH/OK multi-click (absolute esp_timer timestamps, robust at 10Hz). */
    int   clickCount;         /* 0 idle, 1 pending single, 2 pending double */
    int64_t clickDeadlineUs;
    int64_t clickSuppressUs;  /* ignore extra clicks right after a triple */
} bstate_t;

static bstate_t s_btn[BTN_COUNT];
static float    s_clock = 0;

#define QN 32
static event_t s_q[QN];
static int s_head = 0, s_tail = 0;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_raw[BTN_COUNT];
static bool s_logical[BTN_COUNT];
static bool s_home_down;
static bool s_home_mod;     /* HOME used with encoder: no BTN_HOME on release */
static bool s_home_swallow; /* HOME held at boot/lock: swallow release tap */
static int64_t s_lock_until_us;
static uint32_t s_lock_total_ms;
static int s_drop_lock;
static int s_drop_flush;
static int s_drop_btn = -1;
static int  s_enc_count;    /* accumulated raw quadrature edge count */
static int  s_enc_pending;  /* input_take_encoder_delta() accumulator */
static bool s_enc_a, s_enc_b;
static enc_dec_t s_enc_dec; /* runtime decoder (edges/auto/acc/burst) */

#if BTN_ENABLE
static void input_scan_once(void);
static void button_task(void *arg);
#endif

static bool repeatable(btn_id_t b) {
    return b == BTN_UP || b == BTN_DOWN || b == BTN_LEFT || b == BTN_RIGHT;
}

static void emit_locked(ev_type_t type, btn_id_t b) {
    int nx = (s_tail + 1) % QN;
    if (nx == s_head) return; /* drop when full */
    s_q[s_tail].type = type;
    s_q[s_tail].button = b;
    s_q[s_tail].t = s_clock;
    s_tail = nx;
}

/* ---------------- quadrature decoder (pure, shared with enctest) ------- */

static int enc_abs_i(int v) { return v < 0 ? -v : v; }

static int qdec_delta(int prev, int estate) {
    static const int8_t qdec[16] = {
         0, -1,  1,  0,
         1,  0,  0, -1,
        -1,  0,  0,  1,
         0,  1, -1,  0,
    };
    if (prev < 0 || prev > 3 || estate < 0 || estate > 3) return 0;
    return qdec[(prev << 2) | estate];
}

void enc_dec_init(enc_dec_t *d, int edges, bool auto_mode, int init_state) {
    if (!d) return;
    d->prev = init_state & 3;
    d->acc = 0;
    d->edges = (edges == ENC_EDGES_LEGACY) ? ENC_EDGES_LEGACY : ENC_EDGES_PER_DETENT;
    d->auto_mode = auto_mode;
    d->burst_net = 0;
    d->burst_edges = 0;
    d->last_edge_us = 0;
}

void enc_process(enc_dec_t *d, int estate, int64_t now_us, bool locked,
                 enc_result_t *res) {
    if (!d || !res) return;
    res->eq = 0;
    res->nsteps = 0;
    res->legacy_switch = false;
    int eq = qdec_delta(d->prev, estate);
    d->prev = estate & 3;
    res->eq = eq;
    if (locked) {
        /* Boot lock: absorb transients, discard edges and any partial burst. */
        d->acc = 0;
        d->burst_net = 0;
        d->burst_edges = 0;
        return;
    }
    if (eq != 0) {
        if (d->burst_edges > 0 && now_us - d->last_edge_us >= ENC_SETTLE_US) {
            d->burst_net = 0;
            d->burst_edges = 0;
        }
        d->acc += eq;
        d->burst_net += eq;
        d->burst_edges++;
        d->last_edge_us = now_us;
        while (d->acc >= d->edges || d->acc <= -d->edges) {
            int step = d->acc > 0 ? 1 : -1;
            d->acc -= step * d->edges;
            if (res->nsteps < ENC_MAX_STEPS) res->steps[res->nsteps++] = step;
            else break;
        }
        return;
    }
    /* Silence settle: only act when a burst is pending. In auto mode with
     * the default 4 edges/detent, a monotonic 2-edge burst (acc == ±2, same
     * sign as net, no reversals) means a legacy 2-edge/detent encoder:
     * switch to 2 and emit the residual step immediately. */
    if (d->burst_edges > 0 && now_us - d->last_edge_us >= ENC_SETTLE_US) {
        if (d->auto_mode && d->edges == ENC_EDGES_PER_DETENT &&
            enc_abs_i(d->acc) == ENC_EDGES_LEGACY &&
            d->burst_net == d->acc &&
            enc_abs_i(d->burst_net) == d->burst_edges) {
            d->edges = ENC_EDGES_LEGACY;
            res->legacy_switch = true;
            while (d->acc >= d->edges || d->acc <= -d->edges) {
                int step = d->acc > 0 ? 1 : -1;
                d->acc -= step * d->edges;
                if (res->nsteps < ENC_MAX_STEPS) res->steps[res->nsteps++] = step;
                else break;
            }
        }
        d->burst_net = 0;
        d->burst_edges = 0;
    }
}

btn_id_t enc_map_step(int step, bool home, bool home_swallow, bool *home_mod) {
    if (home_mod) *home_mod = false;
    if (!step || home_swallow) return BTN_COUNT;
    int dir = step * (ENC_DIR < 0 ? -1 : 1);
    if (home) {
        if (home_mod) *home_mod = true;
        return dir > 0 ? BTN_RIGHT : BTN_LEFT;
    }
    return dir > 0 ? BTN_DOWN : BTN_UP;
}

void input_init(void) {
    for (int i = 0; i < BTN_COUNT; i++) {
        s_btn[i].down = false;
        s_btn[i].t0 = 0;
        s_btn[i].longFired = false;
        s_btn[i].nextRepeat = 0;
        s_btn[i].clickCount = 0;
        s_btn[i].clickDeadlineUs = 0;
        s_btn[i].clickSuppressUs = 0;
        s_raw[i] = false;
        s_logical[i] = false;
    }
    s_head = s_tail = 0;
    s_clock = 0;
    s_home_down = false;
    s_home_mod = false;
    s_home_swallow = false;
    s_enc_pending = 0;
    s_enc_count = 0;
    enc_dec_init(&s_enc_dec, ENC_EDGES_PER_DETENT, true, 0);
    s_drop_lock = s_drop_flush = 0;
    s_drop_btn = -1;
    s_lock_total_ms = BOOT_INPUT_LOCK_MS;
    s_lock_until_us = esp_timer_get_time() + (int64_t)BOOT_INPUT_LOCK_MS * 1000;

#if BTN_ENABLE
    const int pins[3] = {PIN_BTN_PUSH, PIN_BTN_BACK, PIN_HOME};
    for (int i = 0; i < 3; i++) {
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << pins[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = BTN_ACTIVE_LOW ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = BTN_ACTIVE_LOW ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&cfg);
    }
    /* Cold-power settle: let the pull-ups/RC debounce reach a steady level
     * before taking the initial key state. */
    vTaskDelay(pdMS_TO_TICKS(12));
    int lv_push = gpio_get_level((gpio_num_t)PIN_BTN_PUSH);
    int lv_back = gpio_get_level((gpio_num_t)PIN_BTN_BACK);
    int lv_home = gpio_get_level((gpio_num_t)PIN_HOME);
    s_raw[BTN_PUSH] = BTN_ACTIVE_LOW ? !lv_push : !!lv_push;
    s_raw[BTN_BACK] = BTN_ACTIVE_LOW ? !lv_back : !!lv_back;
    s_raw[BTN_HOME] = BTN_ACTIVE_LOW ? !lv_home : !!lv_home;
    s_logical[BTN_PUSH] = s_raw[BTN_PUSH];
    s_logical[BTN_BACK] = s_raw[BTN_BACK];
    s_home_down = s_raw[BTN_HOME];
    /* A key already held at boot is never treated as a fresh tap on release. */
    s_home_swallow = s_home_down;

    const int enc_pins[2] = {PIN_ENC_A, PIN_ENC_B};
    for (int i = 0; i < 2; i++) {
        gpio_config_t cfg = {
            .pin_bit_mask = 1ULL << enc_pins[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&cfg);
    }
    s_enc_a = !gpio_get_level((gpio_num_t)PIN_ENC_A);
    s_enc_b = !gpio_get_level((gpio_num_t)PIN_ENC_B);
    enc_dec_init(&s_enc_dec, ENC_EDGES_PER_DETENT, true,
                 (s_enc_a << 1) | s_enc_b);
    s_enc_count = 0;
    s_enc_pending = 0;
    xTaskCreate(button_task, "buttons", 3072, NULL, 5, NULL);
#endif
}

void input_flush(void) {
    portENTER_CRITICAL(&s_lock);
    int q = (s_tail - s_head + QN) % QN;
    s_drop_flush += q;
    s_head = s_tail = 0;
    for (int i = 0; i < BTN_COUNT; i++) {
        s_btn[i].down = false;
        s_btn[i].t0 = 0;
        s_btn[i].longFired = false;
        s_btn[i].nextRepeat = 0;
        s_btn[i].clickCount = 0;
        s_btn[i].clickDeadlineUs = 0;
        s_btn[i].clickSuppressUs = 0;
    }
    s_enc_pending = 0;
    s_enc_dec.acc = 0;
    s_enc_dec.burst_net = 0;
    s_enc_dec.burst_edges = 0;
    s_home_mod = false;
    if (s_raw[BTN_HOME]) {
        s_home_down = true;
        s_home_swallow = true;
    } else {
        s_home_down = false;
        s_home_swallow = false;
    }
    s_logical[BTN_PUSH] = s_raw[BTN_PUSH];
    s_logical[BTN_BACK] = s_raw[BTN_BACK];
    portEXIT_CRITICAL(&s_lock);
}

void input_lock(uint32_t ms) {
    if (ms > 5000) ms = 5000;
    s_lock_total_ms = ms;
    s_lock_until_us = esp_timer_get_time() + (int64_t)ms * 1000;
}

bool input_boot_locked(void) {
    return esp_timer_get_time() < s_lock_until_us;
}

void input_boot_diag(int *scan_dropped, int *flush_dropped, int *last_btn,
                     int *lock_remaining_ms, int *lock_total_ms) {
    int64_t rem = s_lock_until_us - esp_timer_get_time();
    if (rem < 0) rem = 0;
    if (scan_dropped) *scan_dropped = s_drop_lock;
    if (flush_dropped) *flush_dropped = s_drop_flush;
    if (last_btn) *last_btn = s_drop_btn;
    if (lock_remaining_ms) *lock_remaining_ms = (int)(rem / 1000);
    if (lock_total_ms) *lock_total_ms = (int)s_lock_total_ms;
}

void input_press(btn_id_t b) {
    if (b < 0 || b >= BTN_COUNT) return;
    portENTER_CRITICAL(&s_lock);
    bstate_t *s = &s_btn[b];
    if (!s->down) {
        s->down = true;
        s->t0 = s_clock;
        s->longFired = false;
        s->nextRepeat = 0;
    }
    portEXIT_CRITICAL(&s_lock);
}

void input_release(btn_id_t b) {
    if (b < 0 || b >= BTN_COUNT) return;
    portENTER_CRITICAL(&s_lock);
    bstate_t *s = &s_btn[b];
    if (s->down) {
        if (!s->longFired) {
            if (b == BTN_PUSH) {
                int64_t now = esp_timer_get_time();
                int64_t win = (int64_t)MULTI_CLICK_MS * 1000;
                if (now < s->clickSuppressUs) {
                    /* 4th+ click right after a triple: swallow it. */
                } else if (s->clickCount > 0 && now <= s->clickDeadlineUs) {
                    s->clickCount++;
                    if (s->clickCount == 2) {
                        s->clickDeadlineUs = now + win;
                    } else if (s->clickCount >= 3) {
                        s->clickCount = 0;
                        s->clickDeadlineUs = 0;
                        s->clickSuppressUs = now + win;
                        emit_locked(EV_TRIPLE, b);
                    }
                } else {
                    /* Previous sequence timed out before input_tick ran. */
                    if (s->clickCount == 1) emit_locked(EV_PRESS, b);
                    else if (s->clickCount == 2) emit_locked(EV_DOUBLE, b);
                    s->clickCount = 1;
                    s->clickDeadlineUs = now + win;
                }
            } else {
                emit_locked(EV_PRESS, b);
            }
        }
        s->down = false;
        emit_locked(EV_RELEASED, b);
    }
    portEXIT_CRITICAL(&s_lock);
}

void input_tick(float dt_ms) {
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_clock += dt_ms;
    for (int i = 0; i < BTN_COUNT; i++) {
        bstate_t *s = &s_btn[i];
        if (i == BTN_PUSH && s->clickCount > 0 && !s->down &&
            now >= s->clickDeadlineUs) {
            if (s->clickCount == 1) emit_locked(EV_PRESS, BTN_PUSH);
            else if (s->clickCount == 2) emit_locked(EV_DOUBLE, BTN_PUSH);
            s->clickCount = 0;
            s->clickDeadlineUs = 0;
        }
        if (!s->down) continue;
        float held = s_clock - s->t0;
        if (!s->longFired && held >= LONG_PRESS_MS) {
            s->longFired = true;
            if (i == BTN_PUSH) {
                /* A hold wins over any partial click sequence. */
                s->clickCount = 0;
                s->clickDeadlineUs = 0;
            }
            emit_locked(EV_LONG, (btn_id_t)i);
            if (repeatable((btn_id_t)i)) s->nextRepeat = s_clock + REPEAT_MS;
        } else if (s->longFired && repeatable((btn_id_t)i)) {
            if (s_clock >= s->nextRepeat) {
                s->nextRepeat += REPEAT_MS;
                emit_locked(EV_REPEAT, (btn_id_t)i);
            }
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

bool input_pop(event_t *out) {
    bool got = false;
    portENTER_CRITICAL(&s_lock);
    if (s_head != s_tail) {
        *out = s_q[s_head];
        s_head = (s_head + 1) % QN;
        got = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return got;
}

bool input_is_down(btn_id_t b) {
    if (b < 0 || b >= BTN_COUNT) return false;
    portENTER_CRITICAL(&s_lock);
    bool down = s_btn[b].down;
    portEXIT_CRITICAL(&s_lock);
    return down;
}

float input_held_ms(btn_id_t b) {
    if (b < 0 || b >= BTN_COUNT) return 0;
    portENTER_CRITICAL(&s_lock);
    float held = s_btn[b].down ? (s_clock - s_btn[b].t0) : 0;
    portEXIT_CRITICAL(&s_lock);
    return held;
}

int input_enc_dir_from_edges(int edges) {
    if (!edges) return 0;
    int step = edges > 0 ? 1 : -1;
    return step * (ENC_DIR < 0 ? -1 : 1);
}

int input_take_encoder_delta(void) {
    portENTER_CRITICAL(&s_lock);
    int v = s_enc_pending;
    s_enc_pending = 0;
    portEXIT_CRITICAL(&s_lock);
    return v;
}

void input_reset_encoder(void) {
    portENTER_CRITICAL(&s_lock);
    s_enc_pending = 0;
    s_enc_dec.acc = 0;
    s_enc_dec.burst_net = 0;
    s_enc_dec.burst_edges = 0;
    portEXIT_CRITICAL(&s_lock);
}

void input_get_encoder_info(input_enc_info_t *out) {
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    out->edges = s_enc_dec.edges;
    out->auto_mode = s_enc_dec.auto_mode;
    out->acc = s_enc_dec.acc;
    out->burst_net = s_enc_dec.burst_net;
    out->burst_edges = s_enc_dec.burst_edges;
    out->count = s_enc_count;
    out->pending = s_enc_pending;
    portEXIT_CRITICAL(&s_lock);
}

void input_set_encoder_mode(int mode) {
    int edges = ENC_EDGES_PER_DETENT;
    bool auto_mode = true;
    if (mode == ENC_EDGES_LEGACY) {
        edges = ENC_EDGES_LEGACY;
        auto_mode = false;
    } else if (mode == ENC_EDGES_PER_DETENT) {
        edges = ENC_EDGES_PER_DETENT;
        auto_mode = false;
    } else if (mode != 0) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    s_enc_dec.edges = edges;
    s_enc_dec.auto_mode = auto_mode;
    s_enc_dec.acc = 0;
    s_enc_dec.burst_net = 0;
    s_enc_dec.burst_edges = 0;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI("input", "encoder mode: edges=%d auto=%d", edges, auto_mode ? 1 : 0);
}

int input_encoder_nvs_value(void) {
    input_enc_info_t i;
    input_get_encoder_info(&i);
    return i.auto_mode ? 0 : i.edges;
}

void input_debug(btn_debug_t *out) {
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    out->push = s_raw[BTN_PUSH];
    out->back = s_raw[BTN_BACK];
    out->home = s_raw[BTN_HOME];
    out->enc_a = s_enc_a;
    out->enc_b = s_enc_b;
    out->enc_count = s_enc_count;
    portEXIT_CRITICAL(&s_lock);
}

#if BTN_ENABLE
static void input_scan_once(void) {
    int lv_push = gpio_get_level((gpio_num_t)PIN_BTN_PUSH);
    int lv_back = gpio_get_level((gpio_num_t)PIN_BTN_BACK);
    int lv_home = gpio_get_level((gpio_num_t)PIN_HOME);
    bool push = BTN_ACTIVE_LOW ? !lv_push : !!lv_push;
    bool back = BTN_ACTIVE_LOW ? !lv_back : !!lv_back;
    bool home = BTN_ACTIVE_LOW ? !lv_home : !!lv_home;

    bool ea = !gpio_get_level((gpio_num_t)PIN_ENC_A);
    bool eb = !gpio_get_level((gpio_num_t)PIN_ENC_B);
    int estate = (ea << 1) | eb;
    int push_next = -1, back_next = -1;   /* -1 none, 0 release, 1 press */
    int64_t now_us = esp_timer_get_time();
    bool locked = (now_us < s_lock_until_us);
    bool legacy_switch = false;

    portENTER_CRITICAL(&s_lock);
    bool push_prev = s_logical[BTN_PUSH];
    bool back_prev = s_logical[BTN_BACK];
    bool home_prev = s_home_down;
    s_raw[BTN_PUSH] = push;
    s_raw[BTN_BACK] = back;
    s_raw[BTN_HOME] = home;
    s_enc_a = ea; s_enc_b = eb;

    enc_result_t er;
    enc_process(&s_enc_dec, estate, now_us, locked, &er);
    int eq = er.eq;
    s_enc_count += eq;

    if (locked) {
        /* Boot hygiene: absorb cold-power transients and held keys without
         * emitting any event; resync state so release does not become a tap. */
        if ((push && !push_prev) || (back && !back_prev) ||
            (home && !home_prev) || eq != 0) {
            s_drop_lock++;
            if (push && !push_prev) s_drop_btn = BTN_PUSH;
            else if (back && !back_prev) s_drop_btn = BTN_BACK;
            else if (home && !home_prev) s_drop_btn = BTN_HOME;
            else s_drop_btn = eq > 0 ? BTN_DOWN : BTN_UP;
        }
        s_home_down = home;
        s_home_mod = false;
        s_home_swallow = home;
        s_logical[BTN_PUSH] = push;
        s_logical[BTN_BACK] = back;
        /* Note: do not clear s_btn[] here; injected input_press()/release() is
         * filtered by app_dispatch's input_boot_locked() guard and counted in
         * boot_cal ignored=..., while physical keys are suppressed above.
         * enc_process(locked=1) already discarded acc/burst. */
        s_enc_pending = 0;
        portEXIT_CRITICAL(&s_lock);
        return;
    }

    s_enc_pending += eq;

    if (home && !s_home_down) s_home_mod = false;

    /* One detent = current runtime edge threshold (4 new board / 2 legacy);
     * each detent emits a logical EV_PRESS (rotation is not held). Residual
     * steps after legacy auto-switch are emitted in the same result. */
    for (int i = 0; i < er.nsteps; i++) {
        bool hmod = false;
        btn_id_t b = enc_map_step(er.steps[i], home, s_home_swallow, &hmod);
        if (hmod) s_home_mod = true;
        if (b != BTN_COUNT) emit_locked(EV_PRESS, b);
    }
    if (er.legacy_switch) legacy_switch = true;

    /* Plain HOME tap (released without rotating) -> BTN_HOME. */
    if (s_home_down && !home) {
        if (!s_home_mod && !s_home_swallow) emit_locked(EV_PRESS, BTN_HOME);
        s_home_mod = false;
        s_home_swallow = false;
    }
    if (!home) s_home_mod = false;
    s_home_down = home;

    if (push != s_logical[BTN_PUSH]) {
        s_logical[BTN_PUSH] = push;
        push_next = push ? 1 : 0;
    }
    if (back != s_logical[BTN_BACK]) {
        s_logical[BTN_BACK] = back;
        back_next = back ? 1 : 0;
    }
    portEXIT_CRITICAL(&s_lock);

    if (legacy_switch) {
        ESP_LOGI("input", "encoder legacy 2 edges/detent detected");
    }

    if (push_next == 1) input_press(BTN_PUSH);
    else if (push_next == 0) input_release(BTN_PUSH);
    if (back_next == 1) input_press(BTN_BACK);
    else if (back_next == 0) input_release(BTN_BACK);
}

static void button_task(void *arg) {
    (void)arg;
    for (;;) {
        input_scan_once();
        vTaskDelay(pdMS_TO_TICKS(1));   /* hardware RC debounce; no software filter */
    }
}

void input_poll_hw(void) {
    /* Kept for compatibility; the real scan runs in button_task(). */
    input_scan_once();
}
#else
void input_poll_hw(void) {}
#endif
