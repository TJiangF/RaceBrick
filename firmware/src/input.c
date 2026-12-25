#include "input.h"
#include "config.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef ENC_EDGES_PER_DETENT
#define ENC_EDGES_PER_DETENT 2
#endif
#ifndef ENC_DIR
#define ENC_DIR 1
#endif

typedef struct {
    bool  down;
    float t0;
    bool  longFired;
    float nextRepeat;
    bool  dblPending;     /* PUSH: a short press is waiting to see if a 2nd follows */
    float dblDeadline;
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
static int  s_enc_prev;
static int  s_enc_count;
static int  s_enc_pending;
static int  s_enc_acc;      /* quadrature edges not yet turned into a detent */
static bool s_enc_a, s_enc_b;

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

void input_init(void) {
    for (int i = 0; i < BTN_COUNT; i++) {
        s_btn[i].down = false;
        s_btn[i].t0 = 0;
        s_btn[i].longFired = false;
        s_btn[i].nextRepeat = 0;
        s_btn[i].dblPending = false;
        s_btn[i].dblDeadline = 0;
        s_raw[i] = false;
        s_logical[i] = false;
    }
    s_head = s_tail = 0;
    s_clock = 0;
    s_home_down = false;
    s_home_mod = false;
    s_enc_acc = 0;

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
    int lv_push = gpio_get_level((gpio_num_t)PIN_BTN_PUSH);
    int lv_back = gpio_get_level((gpio_num_t)PIN_BTN_BACK);
    int lv_home = gpio_get_level((gpio_num_t)PIN_HOME);
    s_raw[BTN_PUSH] = BTN_ACTIVE_LOW ? !lv_push : !!lv_push;
    s_raw[BTN_BACK] = BTN_ACTIVE_LOW ? !lv_back : !!lv_back;
    s_raw[BTN_HOME] = BTN_ACTIVE_LOW ? !lv_home : !!lv_home;
    s_logical[BTN_PUSH] = s_raw[BTN_PUSH];
    s_logical[BTN_BACK] = s_raw[BTN_BACK];
    s_home_down = s_raw[BTN_HOME];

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
    s_enc_prev = (s_enc_a << 1) | s_enc_b;
    s_enc_count = 0;
    s_enc_pending = 0;
    s_enc_acc = 0;
    xTaskCreate(button_task, "buttons", 3072, NULL, 5, NULL);
#endif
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
                /* defer the single press briefly so a quick 2nd press = EV_DOUBLE */
                if (s->dblPending && s_clock < s->dblDeadline) {
                    s->dblPending = false;
                    emit_locked(EV_DOUBLE, b);
                } else {
                    s->dblPending = true;
                    s->dblDeadline = s_clock + DOUBLE_MS;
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
    portENTER_CRITICAL(&s_lock);
    s_clock += dt_ms;
    for (int i = 0; i < BTN_COUNT; i++) {
        bstate_t *s = &s_btn[i];
        if (s->dblPending && !s->down && s_clock >= s->dblDeadline) {
            s->dblPending = false;
            emit_locked(EV_PRESS, (btn_id_t)i);   /* no 2nd press -> plain single */
        }
        if (!s->down) continue;
        float held = s_clock - s->t0;
        if (!s->longFired && held >= LONG_PRESS_MS) {
            s->longFired = true;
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
    s_enc_acc = 0;
    portEXIT_CRITICAL(&s_lock);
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
    static const int8_t qdec[16] = {
         0, -1,  1,  0,
         1,  0,  0, -1,
        -1,  0,  0,  1,
         0,  1, -1,  0,
    };

    int push_next = -1, back_next = -1;   /* -1 none, 0 release, 1 press */

    portENTER_CRITICAL(&s_lock);
    s_raw[BTN_PUSH] = push;
    s_raw[BTN_BACK] = back;
    s_raw[BTN_HOME] = home;
    s_enc_a = ea; s_enc_b = eb;

    int eq = qdec[(s_enc_prev << 2) | estate];
    s_enc_prev = estate;
    s_enc_count += eq;
    s_enc_pending += eq;
    s_enc_acc += eq;

    if (home && !s_home_down) s_home_mod = false;

    /* One detent = ENC_EDGES_PER_DETENT quadrature edges. Each detent emits
     * a logical EV_PRESS; rotation is not a held button (no LONG/REPEAT). */
    while (s_enc_acc >= ENC_EDGES_PER_DETENT || s_enc_acc <= -ENC_EDGES_PER_DETENT) {
        int step = s_enc_acc > 0 ? 1 : -1;
        s_enc_acc -= step * ENC_EDGES_PER_DETENT;
        int dir = step * (ENC_DIR < 0 ? -1 : 1);
        if (home) {
            s_home_mod = true;
            emit_locked(EV_PRESS, dir > 0 ? BTN_RIGHT : BTN_LEFT);
        } else {
            emit_locked(EV_PRESS, dir > 0 ? BTN_DOWN : BTN_UP);
        }
    }

    /* Plain HOME tap (released without rotating) -> BTN_HOME. */
    if (s_home_down && !home) {
        if (!s_home_mod) emit_locked(EV_PRESS, BTN_HOME);
        s_home_mod = false;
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
