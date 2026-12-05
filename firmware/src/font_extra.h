#pragma once
#include <stdint.h>
#include <stdbool.h>

#define FONT_EXTRA_MAX 128
#define FONT_EXTRA_MISSING_MAX 64

void font_extra_load(void);
bool font_extra_has(uint32_t cp);
bool font_extra_get(uint32_t cp, uint8_t bits[32]);
bool font_extra_add(uint32_t cp, const uint8_t bits[32]);
void font_extra_missing_add(uint32_t cp);
int  font_extra_missing_count(void);
uint32_t font_extra_missing_get(int index);
