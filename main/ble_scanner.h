#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize NimBLE BLE 5.0 passive observer (anchors + ASTM F3411 Drone Remote ID + trackers). */
esp_err_t ble_scanner_init(void);

/** True if BLE 5.0 observer is active. */
bool ble_scanner_is_active(void);

/** Total BLE advertisement frames observed. */
uint32_t ble_scanner_frame_count(void);

#ifdef __cplusplus
}
#endif
