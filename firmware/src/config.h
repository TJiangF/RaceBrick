/* RaceBrick firmware configuration.
 * Pins, panel geometry and input timing. Timings must match the web demo
 * (https://github.com/TJiangF/RaceBrick, js/config.js).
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
#if defined(LCD_PANEL_ST7796)
/* 好钜润's ESP32 example runs this module at 20 MHz; 40 MHz doubles the flush
 * bandwidth and still keeps the adapter's flying leads happy. Drop back to
 * 20 MHz (or try 80 MHz) if the panel shows tearing or garbage. */
#ifndef LCD_PCLK_HZ
#define LCD_PCLK_HZ (40 * 1000 * 1000)
#endif
#else
#define LCD_PCLK_HZ (80 * 1000 * 1000)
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
/* no top/bottom chrome any more: pages own the full panel */
#define CONTENT_Y 0
#define CONTENT_H LCD_H

/* 1 = boot into the daylight theme (Settings > THEME toggles at runtime) */
#define START_THEME_LIGHT 0

/* boot backlight level, 0..100 (0 = backlight off) */
#define START_BRIGHTNESS 60

/* WS2812 LED strip: DI on GPIO42 (new PCB), first LED = leftmost. 10 LEDs. */
#define LED_GPIO 42
#define START_LED_BRIGHT 60   /* global LED brightness 0..100 */

/* buzzer (PIN_BEE) global volume 0..100 at boot */
/* bench: speak the test phrase once at boot (0 = silent boot) */
#define RB_BOOT_VOICE 1

#define START_SOUND_VOL 0

/* ---------------- speaker amp NS8002 (new PCB) ----------------
 * io47 = PWM into the amp input, io48 = SD pin (HIGH = shutdown, LOW = on). */
#define PIN_BEE   47
#define PIN_MUTE  48
#define MUTE_LEVEL_ON  0     /* NS8002 SD: low = amplifier enabled */

/* ---------------- panel mounting / rotation ---------------- */
#if defined(LCD_PANEL_ST7796)
/* 好钜润's ESP32 example runs this panel with BGR order and inversion on.
 * Landscape = swap axes; flip MIRROR_X / MIRROR_Y if the self-test quadrants
 * come out mirrored, and LCD_COLOR_ORDER_BGR if red and blue are swapped. */
#define LCD_COLOR_ORDER_BGR 1
#define LCD_SWAP_XY  1
#define LCD_MIRROR_X 0
#define LCD_MIRROR_Y 0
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

/* ---------------- input: RKJXM1015004 5-way + back, V4.0 ----------------
 * Up-io15  Down-io18  Left-io17  Right-io8  Push-io16  Back-io5
 * The stick common pulls PUSH low for every direction. Direction events are
 * decoded from the direction pins; PUSH is emitted only when no direction is
 * active (true center press). Hardware RC debounce is fitted on V4.0, so the
 * firmware performs edge detection only, with no software debounce delay. */
#define BTN_ENABLE   1
#define PIN_BTN_UP    16
#define PIN_BTN_DOWN 17
#define PIN_BTN_LEFT 7
#define PIN_BTN_RIGHT 18
#define PIN_BTN_PUSH 15
#define PIN_BTN_BACK  4
#define BTN_ACTIVE_LOW 1
#define PIN_ENC_A     8
#define PIN_ENC_B    19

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

/* ---------------- other on-board peripherals (new PCB) --------------------
 * I2C (MPU6050) Scl-io6  Sda-io5   (MPU INT not wired)
 * GNSS NEO-M9N  ESP TX-io9  ESP RX-io10  TP-io20
 * Buzzer BEE-io21  WS2812 DI-io48
 * VBAT sense switch/check io47 (drive HIGH to sample)  adc-io1
 * Encoder A-io8  B-io19  (quadrature, raw state exposed in BUTTON DEBUG)
 */
#define PIN_I2C_SCL 6
#define PIN_I2C_SDA 5
#define PIN_MPU_INT (-1)  /* not wired on the new PCB */
#define PIN_GPS_TX  9    /* ESP TX -> NEO-RX (module RX) */
#define PIN_GPS_RX  10   /* ESP RX <- NEO-TX (module TX) */
#define PIN_GPS_TP  20
#define PIN_BEE     47
#define PIN_WS2812  42
#define PIN_VBAT_EN 2    /* CHECK_TOGGLE (new PCB) */
#define PIN_VBAT_ADC 1

/* ---------------- MPU6050 axis correction ----------------
 * The PCB is mounted vertically and the chip silkscreen is reversed (head
 * down), so forward/back and left/right read inverted. Adjust signs/swap here
 * after testing so the G axes match the car. */
#define IMU_SIGN_X (-1)
#define IMU_SIGN_Y (-1)
#define IMU_SIGN_Z ( 1)
#define IMU_SWAP_XY 0
#define IMU_SWAP_XZ 0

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
#define DOUBLE_MS       260   /* two PUSH presses within this window = EV_DOUBLE */

/* ---------------- simulation (mirrors RC.CONFIG) ---------------- */
#define TRK_N           480       /* resampled geometry points per track */
#define TRK_N_LEGACY    360       /* old on-flash track layout */
#define SIM_SPEED       1.0f      /* time multiplier */
#define LED_COUNT       10
#define DIFF_PER_LED    0.5f
#define MAX_LED         5
#define LED_DELTA_WINDOW_M 30.0f
#define DELTA_DEADBAND_S   0.04f
#define LED_SEG_PER_LED    0.10f
#define MAX_LAPS        8
#define TRACE_MAX       160       /* fused points kept per lap */
#define GPS_MAX         80        /* raw GPS points kept per lap */
#define MAX_SECTIONS    8
#define MAX_TRACKS      16
#define HISTORY_RECORDS 32
#define HISTORY_LAPS    64       /* laps kept per race-log record (v2 layout) */
#define REC_INITIAL     4096  /* PSRAM-backed recording buffer, grows as needed */
#define REC_FUSION_LAPS 16    /* completed laps kept for average-track fusion */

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
