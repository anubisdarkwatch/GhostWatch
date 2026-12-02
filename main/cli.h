#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start interactive Serial / Flipper Zero UART CLI task. */
esp_err_t cli_init(void);

#ifdef __cplusplus
}
#endif
