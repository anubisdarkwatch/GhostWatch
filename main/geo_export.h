#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_http_server.h"
#include "gnss_parser.h"
#include "rf_scanner.h"
#include "fusion_engine.h"
#include "drone_rid.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GEO_TRACK_MAX 240

typedef struct {
    double   lat;
    double   lon;
    float    alt_m;
    float    ed_delta_db;
    uint8_t  threat_level;
    uint8_t  threat_score;
    uint8_t  wifi_cnt;
    uint8_t  i154_cnt;
    uint8_t  ble_cnt;
    uint32_t flags;
    uint32_t uptime_s;
} geo_track_pt_t;

void geo_export_init(void);

/** Record a GPS breadcrumb (throttled to every 4s or >8m movement or on alert). */
void geo_export_record(uint64_t now_ms,
                       const gnss_state_t *gnss,
                       const rf_snapshot_t *rf,
                       const ghostwatch_report_t *rep);

/** Stream a 3D Google Earth KML document directly over HTTP chunked response. */
esp_err_t geo_export_send_kml(httpd_req_t *req, const drone_snapshot_t *drones, const rf_snapshot_t *rf);

/** Stream a GeoJSON FeatureCollection directly over HTTP chunked response. */
esp_err_t geo_export_send_geojson(httpd_req_t *req, const drone_snapshot_t *drones, const rf_snapshot_t *rf);

/** Stream a WiGLE v1.4 compatible wardriving CSV of observed Wi-Fi & BLE emitters. */
esp_err_t geo_export_send_wigle(httpd_req_t *req, const gnss_state_t *gnss, const rf_snapshot_t *rf);

/** Return number of recorded GPS breadcrumbs in RAM. */
uint16_t geo_export_point_count(void);

#ifdef __cplusplus
}
#endif
