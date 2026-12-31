#include "mpu6050.h"
#include "config.h"
#include <stdio.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mpu6050";

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static bool s_ok = false;
static int s_chip = MPU_CHIP_NONE;

static bool wr(uint8_t reg, uint8_t val) {
    if (!s_dev) return false;
    uint8_t b[2] = {reg, val};
    return i2c_master_transmit(s_dev, b, 2, 50) == ESP_OK;
}

static bool rd(uint8_t reg, uint8_t *buf, int n) {
    if (!s_dev) return false;
    return i2c_master_transmit_receive(s_dev, &reg, 1, buf, n, 50) == ESP_OK;
}

/* ICM-42670-P: burst 0x09 temp(2) + accel(6) + gyro(6), big-endian int16. */
static bool icm_raw_read(int16_t *rax, int16_t *ray, int16_t *raz,
                         int16_t *rgx, int16_t *rgy, int16_t *rgz,
                         int16_t *rtemp) {
    uint8_t b[14];
    if (!rd(0x09, b, 14)) return false;
    if (rtemp) *rtemp = (int16_t)((b[0] << 8) | b[1]);
    if (rax) *rax = (int16_t)((b[2] << 8) | b[3]);
    if (ray) *ray = (int16_t)((b[4] << 8) | b[5]);
    if (raz) *raz = (int16_t)((b[6] << 8) | b[7]);
    if (rgx) *rgx = (int16_t)((b[8] << 8) | b[9]);
    if (rgy) *rgy = (int16_t)((b[10] << 8) | b[11]);
    if (rgz) *rgz = (int16_t)((b[12] << 8) | b[13]);
    return true;
}

static bool icm_configure(void) {
    /* Soft reset (SIGNAL_PATH_RESET 0x02 bit4), wait >=10 ms. */
    if (!wr(0x02, 0x10)) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    /* PWR_MGMT0: GYRO_MODE=3 (LN), ACCEL_MODE=3 (LN) -> 0x0F. */
    if (!wr(0x1F, 0x0F)) return false;
    vTaskDelay(pdMS_TO_TICKS(50));   /* >=30 ms gyro startup */
    /* GYRO_CONFIG0: GYRO_UI_FS_SEL=3 (+/-250 dps), GYRO_ODR=9 (100 Hz). */
    if (!wr(0x20, 0x69)) return false;
    /* ACCEL_CONFIG0: ACCEL_UI_FS_SEL=3 (+/-2 g), ACCEL_ODR=9 (100 Hz). */
    if (!wr(0x21, 0x69)) return false;
    vTaskDelay(pdMS_TO_TICKS(20));
    /* Read back and verify the configuration actually stuck. */
    uint8_t pm = 0, gc = 0, ac = 0;
    if (!rd(0x1F, &pm, 1) || !rd(0x20, &gc, 1) || !rd(0x21, &ac, 1)) return false;
    if ((pm & 0x0F) != 0x0F) {
        ESP_LOGW(TAG, "ICM-42670 PWR_MGMT0 readback 0x%02X", pm);
        return false;
    }
    if ((gc & 0x7F) != 0x69 || (ac & 0x7F) != 0x69) {
        ESP_LOGW(TAG, "ICM-42670 config readback gyro=0x%02X accel=0x%02X", gc, ac);
        return false;
    }
    return true;
}

/* Discard 8 frames after config and verify the accel vector is plausible
 * (magnitude ~1 g, not zero/saturated/garbage). */
static bool icm_settle_verify(void) {
    int16_t ax = 0, ay = 0, az = 0;
    for (int i = 0; i < 8; i++) {
        icm_raw_read(&ax, &ay, &az, NULL, NULL, NULL, NULL);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    int64_t mag = (int64_t)ax * ax + (int64_t)ay * ay + (int64_t)az * az;
    /* Sane range: 0.25 g .. 4 g (16384 LSB/g) -> squared 16.7M .. 4.3G. */
    const int64_t lo = (int64_t)4096 * 4096;
    const int64_t hi = (int64_t)65536 * 65536;
    bool valid = (mag >= lo && mag <= hi);
    if (!valid) {
        ESP_LOGW(TAG, "ICM-42670 accel invalid after settle: raw=(%d,%d,%d)",
                 ax, ay, az);
    }
    return valid;
}

bool mpu6050_init(void) {
    if (s_ok) return true;
    if (!s_bus) {
        i2c_master_bus_config_t bc = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = PIN_I2C_SDA,
            .scl_io_num = PIN_I2C_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        esp_err_t e = i2c_new_master_bus(&bc, &s_bus);
        if (e != ESP_OK) { ESP_LOGE(TAG, "i2c bus: %s", esp_err_to_name(e)); return false; }
    }

    s_chip = MPU_CHIP_NONE;
    for (int a = 0; a < 2 && !s_ok; a++) {
        uint8_t addr = (a == 0) ? 0x68 : 0x69;
        i2c_device_config_t dc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 400000,
        };
        i2c_master_dev_handle_t dev = NULL;
        if (i2c_master_bus_add_device(s_bus, &dc, &dev) != ESP_OK) continue;
        s_dev = dev;
        uint8_t who = 0;
        bool who_ok = rd(0x75, &who, 1);
        if (who_ok && who == 0x68) {
            /* ---- MPU6050: original init/wake/settle path unchanged ---- */
            wr(0x6B, 0x00);   /* PWR_MGMT_1: wake */
            wr(0x19, 0x07);   /* SMPLRT_DIV: 1k/(1+7) = 125 Hz */
            wr(0x1A, 0x03);   /* CONFIG: DLPF ~44 Hz */
            wr(0x1B, 0x00);   /* GYRO_CONFIG: +/-250 deg/s */
            wr(0x1C, 0x00);   /* ACCEL_CONFIG: +/-2 g */
            s_chip = MPU_CHIP_MPU6050;
            s_ok = true;
            ESP_LOGI(TAG, "MPU6050 found @0x%02X (WHO_AM_I=0x%02X)", addr, who);
            /* Cold-power wake settling: PWR_MGMT_1 leaves sleep after ~30 ms
             * and the DLPF/accel output takes a few 125 Hz frames to settle. */
            vTaskDelay(pdMS_TO_TICKS(100));
            for (int i = 0; i < 8; i++) {
                mpu6050_read_raw_counts(NULL, NULL, NULL, NULL, NULL, NULL, NULL);
                vTaskDelay(pdMS_TO_TICKS(8));
            }
            ESP_LOGI(TAG, "MPU6050 ready (100ms wake wait + 8 discarded frames)");
            return true;
        }
        if (who_ok && who == 0x67) {
            /* ---- TDK ICM-42670-P ---- */
            ESP_LOGI(TAG, "ICM-42670 found @0x%02X (WHO_AM_I=0x%02X)", addr, who);
            bool ok = false;
            for (int attempt = 0; attempt < 2 && !ok; attempt++) {
                if (attempt > 0) ESP_LOGW(TAG, "ICM-42670 config retry %d", attempt + 1);
                if (!icm_configure()) continue;
                if (icm_settle_verify()) ok = true;
            }
            if (ok) {
                s_chip = MPU_CHIP_ICM42670;
                s_ok = true;
                ESP_LOGI(TAG, "ICM-42670 ready (reset + 0x1F=0x0F, 0x20=0x69, 0x21=0x69, 8 discarded frames)");
                return true;
            }
            ESP_LOGW(TAG, "ICM-42670 init failed @0x%02X", addr);
            i2c_master_bus_rm_device(dev);
            s_dev = NULL;
            continue;
        }
        if (who_ok) ESP_LOGW(TAG, "no MPU6050/ICM-42670 @0x%02X (WHO_AM_I=0x%02X)", addr, who);
        else ESP_LOGW(TAG, "no MPU6050/ICM-42670 @0x%02X (no I2C ACK)", addr);
        i2c_master_bus_rm_device(dev);
        s_dev = NULL;
    }
    s_ok = false;
    s_chip = MPU_CHIP_NONE;
    return false;
}

bool mpu6050_present(void) { return s_ok; }

const char *mpu6050_chip_name(void) {
    if (!s_ok) return "none";
    return (s_chip == MPU_CHIP_ICM42670) ? "ICM-42670" : "MPU6050";
}

int mpu6050_chip(void) { return s_ok ? s_chip : MPU_CHIP_NONE; }

bool mpu6050_read_raw_counts(int16_t *rax, int16_t *ray, int16_t *raz,
                             int16_t *rgx, int16_t *rgy, int16_t *rgz,
                             int16_t *rtemp) {
    if (!s_ok) return false;
    if (s_chip == MPU_CHIP_ICM42670) {
        return icm_raw_read(rax, ray, raz, rgx, rgy, rgz, rtemp);
    }
    uint8_t b[14];
    if (!rd(0x3B, b, 14)) return false;
    if (rax) *rax = (int16_t)((b[0] << 8) | b[1]);
    if (ray) *ray = (int16_t)((b[2] << 8) | b[3]);
    if (raz) *raz = (int16_t)((b[4] << 8) | b[5]);
    if (rtemp) *rtemp = (int16_t)((b[6] << 8) | b[7]);
    if (rgx) *rgx = (int16_t)((b[8] << 8) | b[9]);
    if (rgy) *rgy = (int16_t)((b[10] << 8) | b[11]);
    if (rgz) *rgz = (int16_t)((b[12] << 8) | b[13]);
    return true;
}

bool mpu6050_get_accel_config(uint8_t *val) {
    if (!val || !s_ok) return false;
    if (s_chip == MPU_CHIP_ICM42670) {
        uint8_t r = 0;
        if (!rd(0x21, &r, 1)) return false;
        /* ICM ACCEL_UI_FS_SEL: 0=+/-16g,1=+/-8g,2=+/-4g,3=+/-2g
         * -> MPU-style FS_SEL: 0=+/-2g..3=+/-16g. */
        uint8_t sel = (uint8_t)(3 - ((r >> 5) & 3));
        *val = (uint8_t)(sel << 3);
        return true;
    }
    return rd(0x1C, val, 1);
}

bool mpu6050_get_gyro_config(uint8_t *val) {
    if (!val || !s_ok) return false;
    if (s_chip == MPU_CHIP_ICM42670) {
        uint8_t r = 0;
        if (!rd(0x20, &r, 1)) return false;
        /* ICM GYRO_UI_FS_SEL: 0=+/-2000,1=+/-1000,2=+/-500,3=+/-250 dps
         * -> MPU-style FS_SEL: 0=+/-250..3=+/-2000 dps. */
        uint8_t sel = (uint8_t)(3 - ((r >> 5) & 3));
        *val = (uint8_t)(sel << 3);
        return true;
    }
    return rd(0x1B, val, 1);
}

/* Apply chip/board axis correction. ICM-42670-P uses IMU_ICM_* (defaults
 * mirror the MPU6050 IMU_SIGN / IMU_SWAP mapping, so the downstream vehicle
 * frame IMU_BUB / IMU_GM is identical for both chips). */
static void imu_apply_axis(bool icm, float *ax, float *ay, float *az,
                           float *gx, float *gy, float *gz) {
    float axf = *ax, ayf = *ay, azf = *az;
    float gxf = *gx, gyf = *gy, gzf = *gz;
    int swap_xy = icm ? IMU_ICM_SWAP_XY : IMU_SWAP_XY;
    int swap_xz = icm ? IMU_ICM_SWAP_XZ : IMU_SWAP_XZ;
    float sx = icm ? IMU_ICM_SIGN_X : IMU_SIGN_X;
    float sy = icm ? IMU_ICM_SIGN_Y : IMU_SIGN_Y;
    float sz = icm ? IMU_ICM_SIGN_Z : IMU_SIGN_Z;
    if (swap_xy) {
        float t;
        t = axf; axf = ayf; ayf = t;
        t = gxf; gxf = gyf; gyf = t;
    }
    if (swap_xz) {
        float t;
        t = axf; axf = azf; azf = t;
        t = gxf; gxf = gzf; gzf = t;
    }
    *ax = axf * sx; *ay = ayf * sy; *az = azf * sz;
    *gx = gxf * sx; *gy = gyf * sy; *gz = gzf * sz;
}

bool mpu6050_read(float *ax, float *ay, float *az, float *gx, float *gy, float *gz, float *temp_c) {
    int16_t rax, ray, raz, rt, rgx, rgy, rgz;
    if (!mpu6050_read_raw_counts(&rax, &ray, &raz, &rgx, &rgy, &rgz, &rt)) return false;
    bool icm = (s_chip == MPU_CHIP_ICM42670);
    float axf = rax / 16384.0f, ayf = ray / 16384.0f, azf = raz / 16384.0f;
    float gxf = rgx / 131.0f,   gyf = rgy / 131.0f,   gzf = rgz / 131.0f;
    imu_apply_axis(icm, &axf, &ayf, &azf, &gxf, &gyf, &gzf);
    *ax = axf; *ay = ayf; *az = azf;
    *gx = gxf; *gy = gyf; *gz = gzf;
    *temp_c = icm ? (rt / 128.0f + 25.0f) : (rt / 340.0f + 36.53f);
    return true;
}
