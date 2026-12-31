/* Real 6-axis IMU over I2C (RaceBrick 6.0: SCL=GPIO6, SDA=GPIO5). Used by
 * the IMU debug page and the boot/IMU calibration screen. The racing engine's
 * internal sim mpu_t in sim.c is separate.
 *
 * Dual-chip auto-detect on 0x68/0x69 (WHO_AM_I reg 0x75):
 *   0x68 -> MPU6050      (+/-2 g 16384 LSB/g, +/-250 deg/s 131 LSB/(deg/s))
 *   0x67 -> TDK ICM-42670-P (ACCEL_CONFIG0/GYRO_CONFIG0 configured to the same
 *           +/-2 g / +/-250 dps, 100 Hz; temperature raw/128+25)
 * The public mpu6050_* API/semantics are unchanged; mpu6050_get_*_config()
 * returns MPU-style FS_SEL bytes for both chips so existing range parsing and
 * dbgcon output stay valid. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MPU_CHIP_NONE = 0,    /* no supported IMU detected */
    MPU_CHIP_MPU6050 = 1,
    MPU_CHIP_ICM42670 = 2,
} mpu6050_chip_t;

bool mpu6050_init(void);          /* create I2C bus, probe 0x68/0x69, configure */
bool mpu6050_present(void);
const char *mpu6050_chip_name(void);   /* "MPU6050" / "ICM-42670" / "none" */
int mpu6050_chip(void);                /* mpu6050_chip_t */
bool mpu6050_read(float *ax, float *ay, float *az,   /* g */
                  float *gx, float *gy, float *gz,   /* deg/s */
                  float *temp_c);
/* Raw 16-bit sample registers (diagnostics / bench). */
bool mpu6050_read_raw_counts(int16_t *rax, int16_t *ray, int16_t *raz,
                             int16_t *rgx, int16_t *rgy, int16_t *rgz,
                             int16_t *rtemp);
/* Raw register 0x1C (MPU6050 ACCEL_CONFIG) or normalized MPU-style
 * FS_SEL bits [4:3] for ICM-42670-P (0:+/-2g, 1:+/-4g, 2:+/-8g, 3:+/-16g). */
bool mpu6050_get_accel_config(uint8_t *val);
/* Raw register 0x1B (MPU6050 GYRO_CONFIG) or normalized MPU-style
 * FS_SEL bits [4:3] for ICM-42670-P (0:+/-250, 1:+/-500, 2:+/-1000, 3:+/-2000). */
bool mpu6050_get_gyro_config(uint8_t *val);

#ifdef __cplusplus
}
#endif
