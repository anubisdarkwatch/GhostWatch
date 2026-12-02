#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start embedded HTTP server serving tactical dashboard and JSON APIs on port 80. */
esp_err_t web_ui_init(void);

#ifdef __cplusplus
}
#endif
