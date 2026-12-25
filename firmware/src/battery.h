/* Battery voltage sense (RaceBrick 6.0).
 * VBAT_EN (GPIO47) is normally LOW; pulse HIGH to connect the divider, then
 * read VBAT_ADC (GPIO2, ADC1_CH1, shared ADC1 unit via adc1.c). The pin
 * voltage is half the battery (10k/10k divider), so the real battery voltage
 * = measured * 2.
 */
#pragma once

void battery_init(void);
void battery_update(void);   /* call periodically; samples ~1x/second */
int  battery_mv(void);       /* last measured battery voltage in mV (0 = unknown) */
