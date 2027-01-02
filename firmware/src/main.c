/* RaceBrick firmware — ESP32-S3 + ST7789 (360x240 landscape) pixel UI.
 * App shell lives in app.c / screens.c; this file is the main task loop.
 */
#include "config.h"
#include "gfx.h"
#include "lcd.h"
#include "input.h"
#include "app.h"

#include "extflash.h"
#include "race_store.h"
#include "gps.h"
#include "battery.h"
#include "mic.h"
#include "audio.h"
#include "ml307c.h"
#include "rf_switch.h"
#include "esp_system.h"
#include "buzzer.h"
#include "netcfg.h"
#include "nav.h"
#include "btmap.h"
#include "cloud_sync.h"
#include "discovery.h"
#include "boot_logo.h"
#include "splash_fx.h"
#include "perf.h"
#ifdef ROW_DEBUG
#include "dbgcon.h"
#endif
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include <math.h>

#if LCD_SELFTEST
#include <stdio.h>
static void selftest(void) {
    uint16_t RED = RGB565(255, 0, 0), GRN = RGB565(0, 255, 0), BLU = RGB565(0, 0, 255);
    uint16_t WHT = RGB565(255, 255, 255), YEL = RGB565(255, 255, 0), CYA = RGB565(0, 255, 255);
    int f = 0;
    for (;;) {
        gfx_clear(0);
        gfx_rect(0, 0, LCD_W, LCD_H, WHT);
        gfx_rect(1, 1, LCD_W - 2, LCD_H - 2, WHT);
        int hw = LCD_W / 2, hh = LCD_H / 2;
        gfx_fill(2, 2, hw - 3, hh - 3, RED);                 /* top-left  RED   */
        gfx_fill(hw + 1, 2, LCD_W - hw - 3, hh - 3, GRN);    /* top-right GREEN */
        gfx_fill(2, hh + 1, hw - 3, LCD_H - hh - 3, BLU);    /* bot-left  BLUE  */
        gfx_fill(hw + 1, hh + 1, LCD_W - hw - 3, LCD_H - hh - 3, WHT); /* bot-right WHITE */
        for (int x = 0; x < LCD_W; x += 40) gfx_vline(x, 0, LCD_H, CYA);
        gfx_fill(4, 4, 200, 34, 0);
        char lbl[32];
        snprintf(lbl, sizeof lbl, "SELFTEST %dx%d", LCD_W, LCD_H);
        gfx_text(6, 6, lbl, WHT, 1);
        gfx_text(6, 20, "TL R / TR G / BL B / BR W", YEL, 1);
        int bx = (f * 3) % (LCD_W - 24);
        gfx_fill(bx, LCD_H - 24, 24, 20, YEL);
        lcd_flush(gfx_fb());
        f++;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
#endif

static void boot_splash(int brightness, bool boot_ps) {
    gfx_reset_view();
    gfx_set_offset(0, 0);
    gfx_set_scale(UI_SCALE);
    /* New Year limited fireworks: normal boot only when the local UTC+8 date
     * (effective time: RTC, else last NVS-saved UTC) is Dec 31 .. Jan 2.
     * Power-save boot and out-of-window dates keep the original static splash.
     * If RTC is invalid at cold boot and FX did not play, arm a deferred
     * replay for the early main-loop window after 4G/GPS sets the clock. */
    if (!boot_ps && splash_fx_newyear_active()) {
        lcd_set_brightness(brightness);
        splash_fx_play();
        return;
    }
    if (boot_ps) {
        ESP_LOGI("splashfx", "skip (power-save boot)");
    } else if (!splash_fx_rtc_valid()) {
        splash_fx_defer_arm();
        ESP_LOGI("splashfx", "skip (date/time inactive, rtc invalid; deferred)");
    } else {
        ESP_LOGI("splashfx", "skip (date/time inactive)");
    }
    gfx_clear(0);
    int lx = (UI_W - BOOT_LOGO_W) / 2;
    int ly = UI_H / 2 - 30 - BOOT_LOGO_H - 14;
    for (int y = 0; y < BOOT_LOGO_H; y++) {
        for (int x = 0; x < BOOT_LOGO_W; x++) {
            gfx_pixel(lx + x, ly + y, BOOT_LOGO_PX[y * BOOT_LOGO_W + x]);
        }
    }
    int ty = UI_H / 2 - 30;
    gfx_text_center(UI_W / 2, ty, "RACEBRICK", RGB565(0xf2, 0xf2, 0xf5), 2);
    gfx_text_center(UI_W / 2, ty + 28, "BOOTING", RGB565(0x76, 0x7b, 0x84), 1);
    gfx_text_center(UI_W / 2, ty + 52, "PLEASE WAIT", RGB565(0x66, 0xe0, 0xd2), 1);
    gfx_reset_view();
    lcd_flush(gfx_fb());
    lcd_set_brightness(brightness);
}

void app_main(void) {
    bool boot_ps = app_power_save_boot_pref();
    lcd_init();
    gfx_init();
    boot_splash(boot_ps ? POWER_SAVE_BRIGHTNESS : START_BRIGHTNESS, boot_ps);
#if LCD_SELFTEST
    gfx_reset_view();
    selftest();
#endif
#if EXT_FLASH_TEST
    {
        uint8_t id[3] = {0, 0, 0};
        bool ok = ext_flash_probe(id);
        ESP_LOGI("main", "external flash probe: %s JEDEC=%02X %02X %02X",
                 ok ? "OK" : "FAIL", id[0], id[1], id[2]);
    }
#endif
    /* GPS bring-up over UART1 (6.0: ESP RX=IO10, TX=IO9 @ 38400, 1PPS IO18) */
    gps_begin();
    for (int i = 0; i < 5; i++) { gps_poll(); vTaskDelay(pdMS_TO_TICKS(20)); }

    audio_init();   /* continuous MIC + VBAT ADC1 stream (before oneshot fallback) */
    battery_init();
    mic_init();
    rf_switch_init();
    if (!boot_ps) ml307c_start(); /* UART0 (IO43 TX / IO44 RX) is exclusively owned by ML307C */
    else ESP_LOGI("main", "power-save boot: 4G worker skipped");
    input_init();
    buzzer_init();
    int64_t t_init = esp_timer_get_time();
    app_init();
    int64_t t_appinit = esp_timer_get_time();
    app_migrate_records_once();
    app_recover_logs_once();
    int64_t t_netcfg = esp_timer_get_time();
    ESP_LOGI("main", "boot timing: app_init=%lld ms migrate+recover=%lld ms",
             (long long)((t_appinit - t_init) / 1000),
             (long long)((t_netcfg - t_appinit) / 1000));
    {
        int raw_n = race_store_count();
        ESP_LOGI("hist", "history records=%d raw sessions=%d", g.nlog, raw_n);
        for (int i = 0; i < g.nlog; i++)
            ESP_LOGI("hist", "log %d '%s' %dL %.1fs veh=%d %s", i, g.log[i].trackName,
                     g.log[i].lapCount, (double)g.log[i].duration,
                     g.log[i].vehicle & 0x0F,
                     (g.log[i].vehicle & 0x100) ? "CCW" : "CW");
        for (int i = 0; i < raw_n; i++) {
            race_hdr_t rh;
            if (race_store_info(i, &rh))
                ESP_LOGI("hist", "raw %d '%s' %dL %.1fs samples=%u", i,
                         rh.track_name, rh.lap_count,
                         (double)rh.duration_ms / 1000.0, rh.sample_count);
        }
        for (int i = 0; i < g.ntracks; i++)
            ESP_LOGI("trackdump", "%d '%s' geo=%d slot=%d start=%.7f,%.7f "
                     "origin=%.7f,%.7f nscale=%.9f nox=%.6f noy=%.6f",
                     i, g.tracks[i].name, g.tracks[i].geo ? 1 : 0,
                     g.tracks[i].store_slot, g.tracks[i].line_lat,
                     g.tracks[i].line_lon, g.tracks[i].glat0, g.tracks[i].glon0,
                     (double)g.tracks[i].nscale, (double)g.tracks[i].nox,
                     (double)g.tracks[i].noy);
    }
    if (!g.power_save) {
#if WIFI_AP_ALWAYS
        netcfg_start_ap();                           /* direct phone <-> ESP AP */
#else
        if (netcfg_has_creds()) netcfg_start_ap();   /* auto-connect on later boots */
#endif
    } else {
        ESP_LOGI("main", "power-save boot: WiFi AP/STA skipped (NVS credentials kept)");
    }
    ESP_LOGI("main", "hist+netcfg took %lld ms; heap before BLE: int_free=%u int_min=%u dma_free=%u dma_min=%u psram_free=%u",
             (long long)((esp_timer_get_time() - t_netcfg) / 1000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (!g.power_save) btmap_set_enabled(g.set_bt != 0); /* after WiFi reserves its memory */
    else ESP_LOGI("main", "power-save boot: BLE skipped");
    cloud_sync_init();
    if (!g.power_save) discovery_start();
    else ESP_LOGI("main", "power-save boot: UDP discovery skipped");

    ESP_LOGI("racebrick", "RaceBrick UI up (%dx%d) reset_reason=%d power_save=%d",
             LCD_W, LCD_H, (int)esp_reset_reason(), g.power_save ? 1 : 0);

#ifdef ROW_DEBUG
    dbgcon_init();
#endif
    /* Boot hygiene: discard any events queued during init (cold-power button
     * transients) and ignore new input for the first BOOT_INPUT_LOCK_MS so the
     * initial IMU calibration screen is always visible. */
    input_flush();
    input_lock(BOOT_INPUT_LOCK_MS);
    {
        char bc[640];
        app_boot_cal_report(bc, sizeof bc);
        ESP_LOGI("bootcal", "main loop start input_lock=%dms: %s", BOOT_INPUT_LOCK_MS, bc);
    }
    int64_t last = esp_timer_get_time();
    int64_t last_gps_log = 0;
    int64_t fps_window_us = last;
    int fps_frames = 0;
    int fps_value = 0;
    int render_ms = 0, flush_ms = 0;
    int64_t render_us = 0, flush_us = 0;
    /* Three independent cadences:
     *  - service/GNSS/input: 10 ms (100 Hz) normal/race; 50 ms (20 Hz) in
     *    power-save (no race/25 Hz sampling, avoids busy polling);
     *  - app_update (screens_update sampling/animation/calibration/perf):
     *    60 Hz normal/race, 10 Hz power-save;
     *  - render: app_ui_fps() = 60 fps normal, 20 fps race/recording,
     *    10 fps power-save.
     * Rendering never delays gps_poll() or app_update fix-queue draining. */
    int64_t next_service_us = last;
    int64_t next_render_us = last;
    int64_t next_app_us = last;
    int64_t last_app_us = last;
    scid_t last_render_screen = SC_COUNT;
    bool last_render_overlay = false;
    for (;;) {
        int64_t now = esp_timer_get_time();
        bool do_service = (now >= next_service_us);
        bool render_due = (now >= next_render_us);
        bool app_due = (now >= next_app_us);
        if (!do_service && !render_due && !app_due) {
            int64_t wake = next_service_us;
            if (next_render_us < wake) wake = next_render_us;
            if (next_app_us < wake) wake = next_app_us;
            bool precise = (wake == next_render_us) || (wake == next_app_us);
            int64_t rem = wake - now;
            if (rem > 0) {
                if (precise) {
                    int64_t ms = rem / 1000;
                    if (ms > 0) vTaskDelay(pdMS_TO_TICKS(ms));
                    int64_t r2 = wake - esp_timer_get_time();
                    if (r2 > 0 && r2 < 1000) esp_rom_delay_us((uint32_t)r2);
                } else {
                    uint32_t ms = (uint32_t)((rem + 999) / 1000);
                    if (ms < 1) ms = 1;
                    vTaskDelay(pdMS_TO_TICKS(ms));
                }
            }
            continue;
        }

        if (do_service) {
            next_service_us = now + (g.power_save ? 50000 : 10000);
            render_us = 0;
            flush_us = 0;
#ifdef ROW_DEBUG
            dbgcon_poll();
#endif
            gps_poll();
            netcfg_poll();
            btmap_poll();
            cloud_sync_poll();
            battery_update();
            buzzer_update();
            if (now - last_gps_log >= 1000000) { last_gps_log = now; gps_dump(); }
            float dt = (float)(now - last) / 1e6f;
            last = now;
            if (dt < 0) dt = 0;
            if (dt > 0.1f) dt = 0.1f;

            input_tick(dt * 1000.0f);
#if !BTN_ENABLE
            app_autopilot(dt);
#endif

            event_t ev;
            while (input_pop(&ev)) {
                if (splash_fx_holding()) {
                    splash_fx_hold(false);
                    next_render_us = 0;
                }
                app_dispatch(&ev);
            }

            /* remote navigation commands from the phone (HTTP /api/control) */
            int rcmd = netcfg_take_cmd();
            if (rcmd == 1) { app_go(SC_HOME, 1); next_render_us = 0; }
            else if (rcmd == 2) { app_go(SC_PERF, 1); next_render_us = 0; }
            else if (rcmd == 3) { app_go(SC_MODE_SELECT, 1); next_render_us = 0; }
            else if (rcmd == 4) { app_go(SC_GPS_DEBUG, 1); next_render_us = 0; }
            else if (rcmd == 5) { app_go(SC_NAV, 1); g.entered = true; nav_set_active(true); nav_refresh(); next_render_us = 0; }

            int key = netcfg_take_key();
            if (key) {
                btn_id_t b = key == 1 ? BTN_UP : key == 2 ? BTN_DOWN : key == 3 ? BTN_PUSH : BTN_BACK;
                input_press(b);
                input_release(b);
            }

            int gent = 0;
            int gid = netcfg_take_goto(&gent);
            if (gid >= 0) {
                app_go((scid_t)gid, 1);
                if (gid == SC_NAV) { g.entered = true; nav_set_active(true); nav_refresh(); }
                else if (gent) g.entered = true;
                next_render_us = 0;
            }

            /* Screen/overlay changes render immediately (then resume cadence). */
            if (g.cur != last_render_screen || g.overlay_active != last_render_overlay)
                next_render_us = 0;
        }

        /* app_update cadence: 60 Hz normal/race, 10 Hz power-save. dt is the
         * real elapsed time so animations/timers/calibration keep their speed
         * regardless of the faster service tick or render blocking. */
        {
            int64_t anow = esp_timer_get_time();
            if (anow >= next_app_us) {
                float adt = (float)(anow - last_app_us) / 1e6f;
                last_app_us = anow;
                if (adt < 0) adt = 0;
                if (adt > 0.1f) adt = 0.1f;
                app_update(adt);
                int app_hz = g.power_save ? POWER_SAVE_FPS : UI_FRAME_HZ;
                if (app_hz <= 0) app_hz = UI_FRAME_HZ;
                next_app_us = anow + 1000000 / app_hz;
                int64_t aafter = esp_timer_get_time();
                if (next_app_us < aafter) next_app_us = aafter;
                if (g.cur != last_render_screen || g.overlay_active != last_render_overlay)
                    next_render_us = 0;
            }
        }

        if (render_due) {
            int64_t rnow = esp_timer_get_time();
            bool can_render = !g_ui_freeze && !splash_fx_holding();
            if (!can_render) {
                next_render_us = rnow + 50000;   /* stay idle, keep service ticks */
            } else {
                int64_t render_start = rnow;
                bool screen_rendered = app_render();
                render_us = esp_timer_get_time() - render_start;
                render_ms = (int)(render_us / 1000);
                if (!screens_slate_active() && !screens_save_busy()) {
                    char fps_buf[16];
                    snprintf(fps_buf, sizeof fps_buf, "%d", fps_value);
                    int old_font = gfx_font_is_f1();
                    gfx_reset_view();
                    gfx_fill(LCD_W - 44, LCD_H - 14, 40, 12, RGB565(0, 0, 0));
                    gfx_set_font(0);
                    gfx_text_right(LCD_W - 4, LCD_H - 11, fps_buf,
                                   RGB565(0x66, 0xe0, 0xd2), 0);
                    gfx_set_font(old_font);
                }
                static bool cover_hold_flushed;
                static scid_t last_cur = SC_COUNT;
                static uint32_t last_art_seq = 0xFFFFFFFFu;
                static bool media_full = true;
                static bool last_media_live;
                bool cover_hold = (g.cur == SC_COVER_TEST);
                bool media_live = (g.cur == SC_MEDIA && g.entered);
                bool save_no_redraw = screens_save_busy() && !screen_rendered;
                if (save_no_redraw) {
                    /* Progress percentage unchanged: framebuffer already current. */
                } else if (cover_hold) {
                    if (!cover_hold_flushed) {
                        int64_t f0 = esp_timer_get_time();
                        lcd_flush(gfx_fb());
                        flush_us = esp_timer_get_time() - f0;
                        flush_ms = (int)(flush_us / 1000);
                        cover_hold_flushed = true;
                    }
                } else {
                    cover_hold_flushed = false;
                    bool screen_changed = (g.cur != last_cur);
                    bool media_entered = media_live && !last_media_live;
                    uint32_t art_seq = btmap_album_art_seq();
                    if (!media_live || screen_changed || media_entered || g.overlay_active ||
                        media_full || art_seq != last_art_seq) {
                        int64_t f0 = esp_timer_get_time();
                        lcd_flush(gfx_fb());
                        flush_us = esp_timer_get_time() - f0;
                        flush_ms = (int)(flush_us / 1000);
                        media_full = false;
                        last_art_seq = art_seq;
                    } else {
                        /* The media cover is static between tracks. Rewriting its
                         * GRAM area every frame causes visible shimmer/flicker on
                         * this panel, so keep those pixels untouched and refresh
                         * only the surrounding UI. */
                        int64_t f0 = esp_timer_get_time();
                        int pfx = (int)lroundf(14.0f * UI_SCALE);
                        int pfy = (int)lroundf(14.0f * UI_SCALE);
                        int pfx1 = (int)lroundf((14.0f + 96.0f + 14.0f) * UI_SCALE);
                        int pfy1 = (int)lroundf((14.0f + 96.0f) * UI_SCALE);
                        if (pfx1 > LCD_W) pfx1 = LCD_W;
                        if (pfy1 > LCD_H) pfy1 = LCD_H;
                        lcd_flush_rect(gfx_fb(), 0, 0, LCD_W, pfy);
                        lcd_flush_rect(gfx_fb(), 0, pfy1, LCD_W, LCD_H - pfy1);
                        lcd_flush_rect(gfx_fb(), 0, pfy, pfx, pfy1 - pfy);
                        lcd_flush_rect(gfx_fb(), pfx1, pfy, LCD_W - pfx1, pfy1 - pfy);
                        flush_us = esp_timer_get_time() - f0;
                        flush_ms = (int)(flush_us / 1000);
                    }
                }
                last_cur = g.cur;
                last_media_live = media_live;
                last_render_screen = g.cur;
                last_render_overlay = g.overlay_active;

                int bytes = lcd_last_flush_bytes();
                perf_accumulate(render_start, render_us, flush_us, bytes);
                perf_publish((int)g.cur, fps_value, render_ms, flush_ms, bytes);
                perf_publish_render(app_perf_clear_ms, app_perf_screens_ms, app_perf_chrome_ms);
                fps_frames++;
                int64_t fps_now = esp_timer_get_time();
                if (fps_now - fps_window_us >= 1000000) {
                    fps_value = (int)((int64_t)fps_frames * 1000000 / (fps_now - fps_window_us));
                    fps_frames = 0;
                    fps_window_us = fps_now;
                }
                int hz = app_ui_fps();
                if (hz <= 0) hz = UI_FRAME_HZ;
                int64_t frame_us = 1000000 / hz;
                next_render_us = render_start + frame_us;
                if (next_render_us < fps_now) next_render_us = fps_now;
            }
        }
    }
}
