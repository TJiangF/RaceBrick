/* rowing.c — 赛艇 IMU 采集任务（MPU6050 @100Hz） */
#include "rowing.h"
#include "stroke.h"
#include "mpu6050.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "rowing";

#define ROWING_PERIOD_MS 10          /* 100 Hz，与 MPU6050 SMPLRT_DIV=9 对应 */
#define ROWING_TASK_STACK 4096
#define ROWING_TASK_PRIO  4

static stroke_t s_st;
static SemaphoreHandle_t s_lock;
static rowing_live_t s_live;
static bool s_started;
static float s_grav_ref[3];
static bool  s_grav_valid;

static void live_publish(void) {
    rowing_live_t *o = &s_live;
    o->surge = s_st.surge;
    o->force_pct = s_st.force_pct;
    o->spm = s_st.spm;
    o->spm_avg = s_st.spm_avg;
    o->drive_avg = s_st.drive_avg;
    o->stroke_count = s_st.stroke_count;
    o->moving = s_st.moving;
    o->axis_ok = s_st.axis_ok;
    o->axis[0] = s_st.axis[0]; o->axis[1] = s_st.axis[1]; o->axis[2] = s_st.axis[2];
    o->sign = s_st.sign;
    o->peak_ref = s_st.peak_ref;
    o->last = s_st.last;
}

static void rowing_task(void *arg) {
    (void)arg;
    stroke_init(&s_st, ROWING_FS_HZ);
    if (s_grav_valid) {
        stroke_set_gravity(&s_st, s_grav_ref[0] * 9.81f, s_grav_ref[1] * 9.81f, s_grav_ref[2] * 9.81f);
    }
    s_live.ok = true;
    s_live.fs = ROWING_FS_HZ;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        float ax, ay, az, gx, gy, gz, tp;
        if (mpu6050_read(&ax, &ay, &az, &gx, &gy, &gz, &tp)) {
            bool done = stroke_feed(&s_st, ax * 9.81f, ay * 9.81f, az * 9.81f);
            if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
                if (done) s_live.stroke_seq++;
                live_publish();
                s_live.samples++;
                xSemaphoreGive(s_lock);
            }
        } else if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
            s_live.read_fail++;
            xSemaphoreGive(s_lock);
        }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(ROWING_PERIOD_MS));
    }
}

void rowing_init(void) {
    if (s_started) return;
    if (!mpu6050_present()) {
        ESP_LOGW(TAG, "MPU6050 absent - rowing IMU disabled");
        return;
    }
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) { ESP_LOGE(TAG, "mutex OOM"); return; }
    memset(&s_live, 0, sizeof(s_live));
    s_live.fs = ROWING_FS_HZ;
    BaseType_t r = xTaskCreate(rowing_task, "rowing_imu", ROWING_TASK_STACK, NULL,
                               ROWING_TASK_PRIO, NULL);
    if (r != pdPASS) { ESP_LOGE(TAG, "task create failed"); return; }
    s_started = true;
    ESP_LOGI(TAG, "rowing IMU task up @%.0f Hz", ROWING_FS_HZ);
}

bool rowing_available(void) { return s_started; }

void rowing_get(rowing_live_t *out) {
    if (!out) return;
    if (!s_started || !s_lock) { memset(out, 0, sizeof(*out)); return; }
    if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
        *out = s_live;
        xSemaphoreGive(s_lock);
    }
}

void rowing_reset_stats(void) {
    if (!s_started || !s_lock) return;
    if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
        s_st.stroke_count = 0;
        s_st.spm_avg = 0.0f;
        s_st.drive_avg = 0.0f;
        s_st.period_n = 0;
        s_st.have_prev = false;
        s_st.t_first_stroke = 0.0f;
        s_st.t_last_stroke = 0.0f;
        s_st.peak_ref = 0.5f;
        s_st.last.valid = false;
        s_live.stroke_seq = 0;
        live_publish();
        xSemaphoreGive(s_lock);
    }
}

void rowing_set_gravity_ref(float ax_g, float ay_g, float az_g) {
    s_grav_ref[0] = ax_g; s_grav_ref[1] = ay_g; s_grav_ref[2] = az_g;
    s_grav_valid = true;
    if (!s_started || !s_lock) return;
    if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
        stroke_set_gravity(&s_st, ax_g * 9.81f, ay_g * 9.81f, az_g * 9.81f);
        xSemaphoreGive(s_lock);
    }
}

void rowing_feed_gps_speed(float v_ms) {
    if (!s_started || !s_lock) return;
    if (xSemaphoreTake(s_lock, portMAX_DELAY)) {
        stroke_feed_speed(&s_st, v_ms);
        xSemaphoreGive(s_lock);
    }
}
