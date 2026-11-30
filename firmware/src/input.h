/* Input layer. Emits the exact same events as the web demo:
 *   PRESS   short press (on release)
 *   LONG    held >= LONG_PRESS_MS
 *   REPEAT  continuous repeat for Up/Down after LONG
 *   RELEASED physical release
 * Sources: real GPIO (BTN_ENABLE=1) or an external injector (autoplay demo).
 */
#pragma once
#include <stdbool.h>

typedef enum {
    BTN_UP = 0, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_PUSH, BTN_BACK,
    BTN_OK = BTN_PUSH,                 /* legacy alias used by the web demo */
    BTN_COUNT = 6
} btn_id_t;
typedef enum { EV_PRESS, EV_LONG, EV_REPEAT, EV_RELEASED, EV_DOUBLE } ev_type_t;

typedef struct {
    ev_type_t type;
    btn_id_t  button;
    float     t;
} event_t;

/* Raw joystick/encoder state for the settings debug page. PUSH is the common
 * contact and is low for center + every direction. Encoder A/B are active-low
 * contact states; enc_count is the accumulated quadrature count. */
typedef struct {
    bool push, up, down, left, right, back;
    bool enc_a, enc_b;
    int  enc_count;
} btn_debug_t;

void input_init(void);
void input_tick(float dt_ms);
void input_poll_hw(void);              /* kept for compatibility; BTN_ENABLE uses a 1 kHz task */
void input_press(btn_id_t b);
void input_release(btn_id_t b);
bool input_pop(event_t *out);
bool input_is_down(btn_id_t b);
float input_held_ms(btn_id_t b);
void input_debug(btn_debug_t *out);
int input_take_encoder_delta(void);
void input_reset_encoder(void);
