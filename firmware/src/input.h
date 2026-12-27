/* Input layer. Emits the exact same events as the web demo:
 *   PRESS   single short press (after multi-click timeout)
 *   DOUBLE  two quick PUSH presses (after multi-click timeout)
 *   TRIPLE  three quick PUSH presses (emitted immediately on 3rd release)
 *   LONG    held >= LONG_PRESS_MS
 *   REPEAT  continuous repeat for Up/Down after LONG
 *   RELEASED physical release
 * Sources: real GPIO (BTN_ENABLE=1) or an external injector (autoplay demo).
 *
 * RaceBrick 6.0 hardware: HOME / PUSH / BACK buttons + ROTA/ROTB encoder.
 * The input layer keeps the logical UP/DOWN/LEFT/RIGHT/PUSH/BACK events used
 * by the UI and adds BTN_HOME for a plain HOME tap:
 *   rotate          -> UP / DOWN EV_PRESS
 *   HOME + rotate   -> LEFT / RIGHT EV_PRESS
 *   PUSH / BACK     -> PUSH / BACK
 *   HOME (no rotate)-> BTN_HOME EV_PRESS
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BTN_UP = 0, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_PUSH, BTN_BACK, BTN_HOME,
    BTN_OK = BTN_PUSH,                 /* legacy alias used by the web demo */
    BTN_COUNT = 7
} btn_id_t;
typedef enum { EV_PRESS, EV_LONG, EV_REPEAT, EV_RELEASED, EV_DOUBLE, EV_TRIPLE } ev_type_t;

typedef struct {
    ev_type_t type;
    btn_id_t  button;
    float     t;
} event_t;

/* Raw button/encoder state for the settings BTN DEBUG page (6.0 layout).
 * All button flags are true when pressed (active-low contact pulled low).
 * enc_a/enc_b are active-low encoder contact states; enc_count is the
 * accumulated quadrature edge count. */
typedef struct {
    bool push, back, home;
    bool enc_a, enc_b;
    int  enc_count;
} btn_debug_t;

void input_init(void);
void input_tick(float dt_ms);
/* Startup hygiene: clear queued events / held state, and ignore new presses
 * until the boot lock expires. Diagnostics are exposed for `sys boot_cal`. */
void input_flush(void);
void input_lock(uint32_t ms);
bool input_boot_locked(void);
void input_boot_diag(int *scan_dropped, int *flush_dropped, int *last_btn,
                     int *lock_remaining_ms, int *lock_total_ms);
void input_poll_hw(void);              /* kept for compatibility; BTN_ENABLE uses a 1 kHz task */
void input_press(btn_id_t b);
void input_release(btn_id_t b);
bool input_pop(event_t *out);
bool input_is_down(btn_id_t b);
float input_held_ms(btn_id_t b);
void input_debug(btn_debug_t *out);
/* Encoder edges -> logical step: +1 = DOWN/RIGHT, -1 = UP/LEFT, 0 = none. */
int  input_enc_dir_from_edges(int edges);
int  input_take_encoder_delta(void);
void input_reset_encoder(void);
