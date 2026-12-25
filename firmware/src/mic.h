/* Microphone ADC (MIC_ADC, GPIO1 = ADC1_CH0 on RaceBrick 6.0).
 * Shares the ADC1 oneshot unit with battery.c through adc1.c. */
#pragma once

void mic_init(void);
int  mic_read_raw(int samples);   /* averaged raw ADC count, -1 on error */
int  mic_read_mv(int samples);    /* averaged pin voltage in mV, -1 on error */
