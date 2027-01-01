/* RaceBrick firmware configuration.
 * Pins, panel geometry and input timing. Timings must match the web demo
 * (https://github.com/TJiangF/RaceBrick, js/config.js).
 *
 * Hardware revision: RaceBrick 6.0 single board (ESP32-S3).
 * USB Serial/JTAG (GPIO19/GPIO20) is the flash + debug console; UART0
 * (GPIO43/GPIO44) is dedicated to the ML307C 4G module.
 */
#pragma once

/* ---------------- panel wiring (new PCB) ----------------
 * MOSI-io11  SCK-io12  CS-io13  BL-io14  DC-io21 (MISO is not wired) */
#define LCD_MOSI   11
#define LCD_SCLK   12
#define LCD_CS     13
#define LCD_DC     21
#define LCD_RST    (-1)   /* not wired; software reset only */
#define LCD_BL     14

#define LCD_HOST    SPI2_HOST
/* ST7796 on the 6.0 board: SPI2 IO_MUX pins (MOSI 11 / SCLK 12) with DMA.
 * Configurable at build time: -DLCD_PCLK_HZ=60000000 for fallback testing.
 * 80 MHz is the preferred setting; 60 MHz is the conservative fallback if the
 * flying-lead adapter shows tearing/garbage on a particular panel. */
#ifndef LCD_PCLK_HZ
#if defined(LCD_PANEL_ST7796)
#define LCD_PCLK_HZ (80 * 1000 * 1000)
#else
#define LCD_PCLK_HZ (80 * 1000 * 1000)
#endif
#endif

/* 1 = boot straight into a color/geometry test pattern instead of the UI */
#ifndef LCD_SELFTEST
#define LCD_SELFTEST 0
#endif
#define LCD_CMD_BITS 8
#define LCD_PARAM_BITS 8

/* ---------------- panel geometry ---------------- */
#if defined(LCD_PANEL_ST7796)
/* TK035F9629 3.5" IPS on the 好钜润 adapter: ST7796 with a 320x480 GRAM
 * (native portrait 320x480 -> landscape 480x320). */
#define LCD_W   480
#define LCD_H   320
#else
/* Verified on the bench: the module's controller is a standard ST7789S with a
 * 240x320 GRAM (native portrait 240x320 -> landscape 320x240). */
#define LCD_W   320
#define LCD_H   240
#endif
/* ---------------- UI logical canvas + scale ----------------
 * Pages are laid out in a logical UI coordinate system matching the original
 * 320x240 / 3:2 design proportions; the 480x320 ST7796 panel uses a 360x240
 * logical canvas rendered at uniform 4/3 scale so text, margins, icons and
 * charts all grow proportionally. The 320x240 panel stays 1:1. */
#if LCD_W > 320
#define UI_W 360
#else
#define UI_W 320
#endif
#define UI_H 240
#define UI_SCALE ((float)LCD_W / (float)UI_W)
/* no top/bottom chrome any more: pages own the full panel */
#define CONTENT_Y 0
#define CONTENT_H UI_H

/* 1 = boot into the daylight theme (Settings > THEME toggles at runtime) */
#define START_THEME_LIGHT 0

/* boot backlight level, 0..100 (0 = backlight off). On ST7796 the PWM duty
 * uses a softer/capped curve in lcd.c (60 → ~40% duty; old NVS bl=60 stays
 * compatible and becomes softer too). */
#define START_BRIGHTNESS 60

/* Main-loop frame pacing target (Hz). 60 Hz with the fast LCD delta flush
 * gives smoother scrolling; heavy pages naturally run below this cap. */
#ifndef UI_FRAME_HZ
#define UI_FRAME_HZ 60
#endif
/* Race / recording pages: 20 fps render cadence (service/GNSS tick stays 200 Hz). */
#ifndef RACE_UI_FPS
#define RACE_UI_FPS 20
#endif

/* Power save mode (Settings item 0 / dbgcon powersave): radios off,
 * backlight/LED capped while preserving the user's saved values. */
#define POWER_SAVE_BRIGHTNESS       30
#define POWER_SAVE_LED_BRIGHTNESS   10
#define POWER_SAVE_FPS              10

/* WS2812 LED strip: DI on GPIO48 (6.0 LED_DI), first LED = leftmost. 14 LEDs. */
#define LED_GPIO 48
#define START_LED_BRIGHT 60   /* global LED brightness 0..100 */

/* buzzer (PIN_BEE) global volume 0..100 at boot */
/* bench: speak the test phrase once at boot (0 = silent boot). Default 0 so
 * plugging earphones does not blast a voice prompt at boot; when enabled the
 * playback is non-blocking and respects saved volume (capped at 60%). */
#define RB_BOOT_VOICE 0

#define START_SOUND_VOL 0

/* ---------------- speaker amp NS8002 (6.0) ----------------
 * io42 = SOUND, PWM into the amp input. On 6.0 the NS8002 SD pin is tied to
 * GND (amplifier always enabled), so there is no MCU mute line (PIN_MUTE -1).
 * Keep the idle ultrasonic 50 % PWM so the speaker stays silent. */
#define PIN_BEE   42
#define PIN_MUTE  (-1)       /* NS8002 SD tied to GND on 6.0: no GPIO mute */
#define MUTE_LEVEL_ON  0     /* NS8002 SD: low = amplifier enabled (legacy) */

/* ---------------- panel mounting / rotation ---------------- */
#if defined(LCD_PANEL_ST7796)
/* 好钜润's ESP32 example runs this panel with BGR order and inversion on.
 * Landscape = swap axes; 6.0 board mounting is rotated 180 deg relative to
 * the 4.0 panel, so both MIRROR_X and MIRROR_Y are flipped to 1.
 * LCD_COLOR_ORDER_BGR fixes red/blue swap if needed. */
#define LCD_COLOR_ORDER_BGR 1
#define LCD_SWAP_XY  1
#define LCD_MIRROR_X 1
#define LCD_MIRROR_Y 1
#define LCD_INVERT   1
#define LCD_GAP_X    0
#define LCD_GAP_Y    0
#else
/* verified on the bench: CFG4 = S1 X1 Y0 I0 */
#define LCD_COLOR_ORDER_BGR 0
#define LCD_SWAP_XY  1
#define LCD_MIRROR_X 1
#define LCD_MIRROR_Y 0
#define LCD_INVERT   0
/* some 240x360 panels need a small offset (in native portrait coords) */
#define LCD_GAP_X    0
#define LCD_GAP_Y    0
#endif

/* ---------------- NavBridge phone frame (BLE) ----------------
 * The phone app still streams 320x240; render_phone() scales it to the panel.
 * Raise these to LCD_W/LCD_H once NavBridge streams the new size. */
#define BT_FRAME_W 320
#define BT_FRAME_H 240

/* ---------------- input: 6.0 HOME / PUSH / BACK + ROTA/ROTB encoder -------
 * PUSH-io16  BACK-io4  HOME-io17 (all active-low buttons, internal pull-ups)
 * Encoder ROTA-io7 / ROTB-io15 (quadrature, internal pull-ups, active low).
 * The 4.0 RKJXM1015004 5-way switch is gone. input.c maps the 6.0 hardware to
 * the existing logical button events:
 *   rotate          -> BTN_UP / BTN_DOWN EV_PRESS
 *   HOME + rotate   -> BTN_LEFT / BTN_RIGHT EV_PRESS
 *   PUSH / BACK tap -> BTN_PUSH / BTN_BACK
 *   HOME tap        -> BTN_HOME (global: home root / cancel overlay)
 * Hardware RC debounce is fitted; the scanner does edge detection at 1 kHz.
 * New board 20-position encoder: 1 detent = full quadrature cycle = 4 AB
 * edges (default ENC_EDGES_PER_DETENT=4). Legacy 2-edge/detent encoders are
 * auto-detected while in auto mode (see input.c / `enc` / `enctest`):
 * after >=100 ms silence with a monotonic 2-edge burst (acc == ±2), the
 * runtime edge threshold switches to ENC_EDGES_LEGACY=2 and the residual
 * 2 edges emit the first step. Manual override: `enc 2|4|auto` (NVS
 * `encedges` 0=auto/2/4).
 * ENC_DIR: set to -1 if the encoder reads backwards on the 6.0 board. */
#define BTN_ENABLE   1
#define PIN_BTN_PUSH 16
#define PIN_BTN_BACK  4
#define PIN_HOME     17
#define BTN_ACTIVE_LOW 1
#define PIN_ENC_A     7
#define PIN_ENC_B     15
#define ENC_EDGES_PER_DETENT 4   /* 20-pos new board: 4 AB edges per detent */
#define ENC_EDGES_LEGACY     2   /* old board: 2 AB edges per detent */
#define ENC_AUTO_SETTLE_MS   100 /* silence window for legacy auto-detect */
#define ENC_DIR       1
/* Ignore input events for this long after the main loop starts (cold-power
 * button/encoder transients must never skip the boot IMU calibration screen). */
#define BOOT_INPUT_LOCK_MS 450

/* Keep the RaceBrick-XXXX SoftAP available even without saved home WiFi, so
 * the phone can connect directly for track/session sync. */
#define WIFI_AP_ALWAYS 1
/* 0.25 dBm units: 34 = 8.5 dBm. Lower peak current helps USB/battery rails. */
#define WIFI_AP_TX_POWER_QDBM 80

/* ---------------- external storage: SD NAND (HHW4GS60I-B1, SD 2.0 SPI) ----
 * FLASH-CS-io40  FLASH-MISO-io39  FLASH-SCK-io41  FLASH-MOSI-io38
 * uses SPI3 (the LCD stays on SPI2). The card does ECC / wear levelling /
 * bad-block handling internally, so the host only sees 512-byte blocks. */
#define EXT_FLASH_CS    40
#define EXT_FLASH_MISO  39
#define EXT_FLASH_SCLK  41
#define EXT_FLASH_MOSI  38
#define EXT_FLASH_HZ    (20 * 1000 * 1000)   /* SD SPI: 25 MHz max */
#define EXT_FLASH_TEST  1     /* boot probe: card init + CID, non-destructive */

/* ---------------- other on-board peripherals (6.0 board) ----------------
 * I2C IMU (MPU6050 / ICM-42670-P) SCL-io6  SDA-io5   (INT not wired)
 * GNSS NEO-M9N  ESP TX-io9  ESP RX-io10  TP(1PPS)-io18
 *   RF path through U7 XAPE4259-S63 switch, CTRL on RF_SWITCH io8
 * ML307C 4G     UART0 ESP TX-io43 -> module RX, ESP RX-io44 <- module TX
 * SOUND (NS8002 PWM) io42, WS2812 LED_DI io48 (14 LEDs)
 * VBAT sense: CHECK_TOGGLE io47 (drive HIGH to sample, low idle),
 *   VBAT_ADC io2 = ADC1_CH1 (divider 1:2, reading x2)
 * MIC_ADC io1 = ADC1_CH0 (microphone, shares ADC1 unit with battery)
 */
#define PIN_I2C_SCL 6
#define PIN_I2C_SDA 5
#define PIN_MPU_INT (-1)  /* not wired on the new PCB */
#define PIN_GPS_TX  9    /* ESP TX -> NEO-RX (module RX) */
#define PIN_GPS_RX  10   /* ESP RX <- NEO-TX (module TX) */
#define PIN_GPS_TP  18   /* NEO-M9N time pulse (1PPS) */
#define PIN_WS2812  48
#define PIN_VBAT_EN 47   /* CHECK_TOGGLE: HIGH = divider connected */
#define PIN_VBAT_ADC 2   /* VBAT_CHECK (ADC1_CH1) */
#define PIN_MIC_ADC 1    /* MIC_ADC (ADC1_CH0) */
#define PIN_RF_SWITCH 8  /* U7 XAPE4259-S63 CTRL (RF antenna select) */
#define RF_SWITCH_DEFAULT 0   /* 0 = internal antenna, 1 = external antenna */
#define PIN_ML307_TX 43  /* UART0 TX -> ML307C RX */
#define PIN_ML307_RX 44  /* UART0 RX <- ML307C TX */
#define PIN_ML307_BAUD 115200

/* GPIO19/20 are the ESP32-S3 native USB D-/D+ (USB Serial/JTAG console and
 * flashing); never configure them as GPIO. */

/* ---------------- MPU6050 axis correction ----------------
 * The PCB is mounted vertically and the chip silkscreen is reversed (head
 * down), so forward/back and left/right read inverted. Adjust signs/swap here
 * after testing so the G axes match the car. */
#define IMU_SIGN_X (-1)
#define IMU_SIGN_Y (-1)
#define IMU_SIGN_Z ( 1)
#define IMU_SWAP_XY 0
#define IMU_SWAP_XZ 0

/* ICM-42670-P (new board) axis correction, applied by mpu6050.c instead of
 * the MPU6050 values above. Defaults mirror the MPU6050 mapping so both chips
 * produce the same downstream vehicle frame (IMU_BUB / IMU_GM unchanged);
 * tune here if the ICM package is mounted differently on the new board. */
#define IMU_ICM_SIGN_X IMU_SIGN_X
#define IMU_ICM_SIGN_Y IMU_SIGN_Y
#define IMU_ICM_SIGN_Z IMU_SIGN_Z
#define IMU_ICM_SWAP_XY IMU_SWAP_XY
#define IMU_ICM_SWAP_XZ IMU_SWAP_XZ

/* IMU debug bubble mapping (tuned on the bench): which signed axis is
 * "forward" (+ = dot up) and "left" (+ = dot left). If the car mounting
 * makes the dot disagree, adjust these. */
/* Inertial ("seat") feel: accelerating forward throws the ball back (down),
 * turning left throws it right. */
#define IMU_BUB_FWD_AXIS 2     /* Z = forward/back */
#define IMU_BUB_FWD_SIGN (-1)  /* forward -> dot down (backward) */
#define IMU_BUB_LAT_AXIS 0     /* X = left/right */
#define IMU_BUB_LAT_SIGN (-1)  /* left -> dot right */

/* Racing G-meter axes (G-G plot: right positive, forward positive). */
#define IMU_GM_LAT_AXIS  0     /* X = lateral */
#define IMU_GM_LAT_SIGN  (-1)  /* right = + */
#define IMU_GM_LONG_AXIS 2     /* Z = longitudinal */
#define IMU_GM_LONG_SIGN ( 1)  /* accelerating = + */

/* ---------------- interaction timing (ms), identical to the web demo ------- */
#define LONG_PRESS_MS   600
#define REPEAT_MS       110
#define DOUBLE_MS       260   /* legacy double-click window */
/* Multi-click discriminator for PUSH/OK: 1=EV_PRESS, 2=EV_DOUBLE, 3=EV_TRIPLE.
 * Uses absolute esp_timer timing so it stays reliable at psave 10Hz. */
#define MULTI_CLICK_MS  300

/* ---------------- simulation (mirrors RC.CONFIG) ---------------- */
#define TRK_N           480       /* resampled geometry points per track */
#define TRK_N_LEGACY    360       /* old on-flash track layout */
#define SIM_SPEED       1.0f      /* time multiplier */
#define LED_COUNT       14
#define DIFF_PER_LED    0.5f
/* Diff LED bar: 14 LEDs = 7 red left (LED6..0, slower) + 7 green right
 * (LED7..13, faster); 1 LED per 0.05s delta, full bar at |delta| >= 0.35s.
 * Data source stays the 30 m recent-window deltaSeg (engine_compute_diff). */
#define MAX_LED         7
#define LED_DELTA_WINDOW_M 30.0f
/* Screen delta display / neutral deadband (seconds): |delta| <= 0.10s is
 * neutral (white surface), > +0.10 red, < -0.10 green; the screen colour
 * additionally uses DELTA_COLOR_HOLD_S hysteresis to avoid flicker. */
#define DELTA_DEADBAND_S   0.10f
#define DELTA_COLOR_HOLD_S 0.25f
#define LED_SEG_PER_LED    0.05f
/* UI/display downsample constants (storage & logic lap/record counts are
 * dynamic and limited only by the storage pools). */
#define TRACE_MAX       160       /* preview points kept per lap */
#define GPS_MAX         80        /* raw GPS points kept per lap */
#define MAX_SECTIONS    8         /* format/display sections */
#define REC_INITIAL     4096  /* PSRAM-backed recording buffer, grows as needed */

/* performance test: default launch threshold in 0.01 g (Settings > LAUNCH G) */
#define START_PERF_TRIG 15
#define PERF_BRAKE_G    0.25f

/* MPU6050 + GPS/IMU fusion (RC.CONFIG.IMU) */
#define TRACK_WIDTH_M  5.0f   /* default modelled track width, metres */
#define START_LINE_WIDTH_M 10.0f
#define START_LINE_HALF_M  (START_LINE_WIDTH_M * 0.5f)
/* New Track: let a fresh GNSS receiver settle before learning the start line.
 * The first few fixes can wander by several metres, which rotates the gate. */
#define REC_START_WARMUP_MS      4000.0f
#define REC_START_WARMUP_FIXES   40
#define REC_START_MIN_TRAVEL_M   6.0f
#define REC_START_HEADING_POINTS 14
#define IMU_CALIB_MS        1500.0f
#define IMU_STABLE_TILT     0.025f
#define IMU_STABLE_GYRO     3.0f
#define IMU_STABLE_WIN      20
#define IMU_STABLE_PEAK_A   0.15f
#define IMU_STABLE_PEAK_G   15.0f
#define IMU_STABLE_GRAVITY  0.20f
#define IMU_ACC_NOISE   0.012f
#define IMU_GYRO_NOISE  0.35f
#define GPS_NOISE       0.017f
#define GPS_HZ          8.0f
#define GPS_DROPOUT     0.06f
#define FUSION_ALPHA_CHASSIS  0.45f
#define FUSION_BETA_CHASSIS   0.12f
#define FUSION_ACC_CHASSIS    0.8f
#define FUSION_ALPHA_STEER    0.85f
#define FUSION_BETA_STEER     0.35f
#define FUSION_ACC_STEER      0.05f
