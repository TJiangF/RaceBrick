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

/* ---------------- quadrature encoder decoder (shared with `enctest`) ----
 * Pure/deterministic: hardware scan feeds the sampled AB state every 1 ms
 * via enc_process(); enctest feeds synthetic AB sequences through the exact
 * same function. No GPIO/NVS/RTOS access inside these helpers. */
#define ENC_MAX_STEPS 4
typedef struct {
    int prev;          /* previous 2-bit AB state (0..3) */
    int acc;           /* quadrature edges not yet turned into a detent */
    int edges;         /* current edges/detent: ENC_EDGES_PER_DETENT or 2 */
    bool auto_mode;    /* legacy 2-edge auto-detect enabled */
    int burst_net;     /* signed edge sum since last silence settle */
    int burst_edges;   /* raw edge count since last silence settle */
    int64_t last_edge_us;
} enc_dec_t;

typedef struct {
    int eq;                       /* quadrature delta of this sample (0/±1) */
    int steps[ENC_MAX_STEPS];     /* decoded detent steps, latest sample */
    int nsteps;
    bool legacy_switch;           /* switched to legacy 2 edges/detent now */
} enc_result_t;

void enc_dec_init(enc_dec_t *d, int edges, bool auto_mode, int init_state);
/* Feed one AB sample (2-bit state) at now_us. locked=1 discards edges and
 * clears pending/burst (boot lock). With eq==0 it also performs the silence
 * settle and legacy 2-edge auto-detection. */
void enc_process(enc_dec_t *d, int estate, int64_t now_us, bool locked,
                 enc_result_t *res);
/* Map a raw quadrature step (+1/-1) to a logical button event; applies
 * ENC_DIR, HOME+rotate -> LEFT/RIGHT, otherwise UP/DOWN. Returns BTN_COUNT
 * when rotation is swallowed (home_swallow). Sets *home_mod when HOME+rotate. */
btn_id_t enc_map_step(int step, bool home, bool home_swallow, bool *home_mod);

/* Runtime encoder config (main-loop / dbgcon context only; never NVS). */
typedef struct {
    int edges;
    bool auto_mode;
    int acc;
    int burst_net;
    int burst_edges;
    int count;         /* accumulated raw quadrature edge count */
    int pending;       /* input_take_encoder_delta() accumulator */
} input_enc_info_t;

void input_get_encoder_info(input_enc_info_t *out);
/* mode: 0 = auto (default 4 + legacy auto-detect), 2 or 4 = manual override.
 * Clears pending partial edges; never touches NVS. */
void input_set_encoder_mode(int mode);
int  input_encoder_nvs_value(void);   /* 0=auto, 2, 4 for NVS `encedges` */
