#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "fusion_engine.h"
#include "gnss_parser.h"
#include "rf_scanner.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOG_RING_MAX 32

typedef struct {
    uint32_t uptime_s;
    uint32_t utc_sec;
    uint8_t  level;
    uint8_t  score;
    uint32_t flags;
    double   lat;
    double   lon;
    float    rf_jaccard;
    float    ed_delta_db;
    char     summary[96];
} ghostwatch_log_entry_t;

/** Mount MicroSD card over SPI (gracefully falls back to RAM ring buffer if absent). */
esp_err_t sd_logger_init(void);

/** True if MicroSD FATFS is currently mounted. */
bool sd_logger_is_mounted(void);

/** Current session file path on SD card (or "RAM-ONLY"). */
const char *sd_logger_session_path(void);

/** Log one 1 Hz telemetry snapshot (writes JSONL to SD + captures alerts to RAM & alerts.csv). */
void sd_logger_record(uint64_t now_ms,
                      const gnss_state_t *gnss,
                      const rf_snapshot_t *rf,
                      const ghostwatch_report_t *rep);

/** Log one CSI Perimeter Tripwire breach event to /sdcard/GHOSTWATCH/sentry_breaches.csv. */
void sd_logger_record_csi_breach(uint32_t uptime_s, uint8_t motion_score, uint8_t thresh);

/** Copy recent alert entries from RAM ring buffer (newest last). Returns count copied. */
size_t sd_logger_get_recent_alerts(ghostwatch_log_entry_t *out, size_t max_entries);

#ifdef __cplusplus
}
#endif
