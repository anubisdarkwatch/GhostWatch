#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cam_foxhunt.h"
#include "csi_radar.h"
#include "drone_rid.h"
#include "esp_err.h"
#include "fusion_engine.h"
#include "gnss_parser.h"
#include "rf_scanner.h"
#include "rf_zones.h"
#include "shadow_detector.h"
#include "spoof_sim.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t               uptime_ms;
    gnss_state_t           gnss;
    rf_snapshot_t          rf;
    ghostwatch_report_t     report;
    drone_snapshot_t       drones;
    csi_radar_snapshot_t   csi;
    shadow_snapshot_t      shadows;
    rf_zone_snapshot_t     zones;
    cam_foxhunt_snapshot_t camfox;
    ghostwatch_sim_mode_t   sim_mode;
} ghostwatch_telemetry_t;

void ghostwatch_get_telemetry(ghostwatch_telemetry_t *out);
void ghostwatch_set_sim_mode(ghostwatch_sim_mode_t mode);
void ghostwatch_reset_baseline(void);
void ghostwatch_set_stream(bool enable);
bool ghostwatch_get_stream(void);
esp_err_t ghostwatch_save_rf_zone(const char *name);

#ifdef __cplusplus
}
#endif
