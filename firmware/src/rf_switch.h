/* RF antenna switch U7 (XAPE4259-S63) CTRL on GPIO8 (RaceBrick 6.0).
 * Confirmed wiring: level 0 = internal antenna, level 1 = external antenna.
 * Boot level = RF_SWITCH_DEFAULT (0 = internal); Settings > RF ANTENNA
 * persists the user choice in NVS ("rfant"). The bench command 'rfsw 0|1'
 * can still flip it for testing. */
#pragma once

void rf_switch_init(void);
void rf_switch_set(int level);   /* 0 = low, non-zero = high */
int  rf_switch_get(void);        /* last driven level */
