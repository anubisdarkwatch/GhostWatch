#pragma once

#include "esp_err.h"
#include "ghostwatch_app.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize dedicated UART0 (GPIO16/17 -> Flipper Pins 13/14) bridge at 115200 8N1. */
esp_err_t flipper_bridge_init(void);

/** Enable/disable mirroring $SS/$ED/$EB/$SK/$EX/$FX telemetry frames over USB-C (Cardputer Zero). */
void flipper_bridge_set_usb_stream(bool on);
bool flipper_bridge_get_usb_stream(void);

/** Handle a CMD:* control line received over either UART0 (Flipper) or USB-C (Cardputer Zero). */
void flipper_bridge_handle_cmd(char *line);

/** Push 1 Hz compact telemetry frames ($SS, $ED, $EB, $SK, $EX) to companion apps. */
void flipper_bridge_publish(const ghostwatch_telemetry_t *t);

/** Push fast 2 Hz Foxhunt Geiger RSSI frame ($FX) when a target is locked. */
void flipper_bridge_publish_fox_fast(uint64_t now_ms);

#ifdef __cplusplus
}
#endif
