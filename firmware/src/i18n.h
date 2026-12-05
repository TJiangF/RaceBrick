#pragma once
#include <stdbool.h>

void i18n_set_lang(int lang);
int  i18n_lang(void);
bool i18n_is_zh(void);
const char *i18n_tr(const char *s);
