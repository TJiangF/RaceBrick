/* Real MPU6050 over I2C (RaceBrick 6.0: SCL=GPIO6, SDA=GPIO5). Used by the
 * IMU debug page and the boot/IMU calibration screen. The racing engine's
 * internal sim mpu_t in sim.c is separate.
 * Accel is configured +/-2 g (16384 LSB/g), gyro +/-250 deg/s (131 LSB/(deg/s)). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool mpu6050_init(void);          /* create I2C bus, probe 0x68/0x69, configure */
bool mpu6050_present(void);
bool mpu6050_read(float *ax, float *ay, float *az,   /* g */
                  float *gx, float *gy, float *gz,   /* deg/s */
                  float *temp_c);
/* Raw 16-bit sample registers (diagnostics / bench). */
bool mpu6050_read_raw_counts(int16_t *rax, int16_t *ray, int16_t *raz,
                             int16_t *rgx, int16_t *rgy, int16_t *rgz,
                             int16_t *rtemp);
/* Register 0x1C (ACCEL_CONFIG): FS_SEL bits [4:3] -> 0:+/-2g, 1:+/-4g, ... */
bool mpu6050_get_accel_config(uint8_t *val);
bool mpu6050_get_gyro_config(uint8_t *val);    /* register 0x1B */
