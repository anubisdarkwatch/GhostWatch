#pragma once

#include "esp_err.h"
#include "ghostwatch_app.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize dedicated UART0 (GPIO16/17 -> Flipper Pins 13/14) bridge at 115200 8N1. */
esp_err_t flipper_bridge_init(void);

/** Push 1 Hz compact telemetry frames ($SS, $ED, $EB, $SK, $EX) to the Flipper Zero companion app. */
void flipper_bridge_publish(const ghostwatch_telemetry_t *t);

/** Push fast 2 Hz Foxhunt Geiger RSSI frame ($FX) when a target is locked. */
void flipper_bridge_publish_fox_fast(uint64_t now_ms);

#ifdef __cplusplus
}
#endif
