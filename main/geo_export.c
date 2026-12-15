#include "geo_export.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_geo_mtx = NULL;
static geo_track_pt_t s_pts[GEO_TRACK_MAX];
static uint16_t s_head = 0;
static uint16_t s_count = 0;
static uint64_t s_last_rec_ms = 0;

void geo_export_init(void)
{
    memset(s_pts, 0, sizeof(s_pts));
    s_head = 0;
    s_count = 0;
    s_last_rec_ms = 0;
    if (!s_geo_mtx) {
        s_geo_mtx = xSemaphoreCreateMutex();
    }
}

void geo_export_record(uint64_t now_ms,
                       const gnss_state_t *gnss,
                       const rf_snapshot_t *rf,
                       const ghostwatch_report_t *rep)
{
    if (!gnss || !rf || !rep || !gnss->has_fix) return;
    bool urgent = (rep->level >= THREAT_WARNING);
    if (!urgent && s_last_rec_ms > 0 && (now_ms - s_last_rec_ms) < 4000ULL) {
        return;
    }

    if (s_geo_mtx && xSemaphoreTake(s_geo_mtx, pdMS_TO_TICKS(30)) == pdTRUE) {
        geo_track_pt_t *p = &s_pts[s_head];
        p->lat = gnss->lat_deg;
        p->lon = gnss->lon_deg;
        p->alt_m = gnss->alt_m;
        p->ed_delta_db = rf->ed_mean_delta_db;
        p->threat_level = (uint8_t)rep->level;
        p->threat_score = rep->fused_score;
        p->wifi_cnt = rf->wifi_count;
        p->i154_cnt = rf->ieee154_count;
        p->ble_cnt = rf->ble_count;
        p->flags = rep->alert_flags;
        p->uptime_s = (uint32_t)(now_ms / 1000ULL);

        s_head = (uint16_t)((s_head + 1U) % GEO_TRACK_MAX);
        if (s_count < GEO_TRACK_MAX) s_count++;
        s_last_rec_ms = now_ms;
        xSemaphoreGive(s_geo_mtx);
    }
}

uint16_t geo_export_point_count(void)
{
    return s_count;
}

static size_t copy_points(geo_track_pt_t *dst, size_t max_n)
{
    size_t n = 0;
    if (s_geo_mtx && xSemaphoreTake(s_geo_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        uint16_t start = (s_count < GEO_TRACK_MAX) ? 0 : s_head;
        for (uint16_t i = 0; i < s_count && n < max_n; i++) {
            dst[n++] = s_pts[(start + i) % GEO_TRACK_MAX];
        }
        xSemaphoreGive(s_geo_mtx);
    }
    return n;
}

esp_err_t geo_export_send_kml(httpd_req_t *req, const drone_snapshot_t *drones, const rf_snapshot_t *rf)
{
    (void)rf;
    httpd_resp_set_type(req, "application/vnd.google-earth.kml+xml");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"ghostwatch_map.kml\"");

    geo_track_pt_t *pts = (geo_track_pt_t *)malloc(GEO_TRACK_MAX * sizeof(geo_track_pt_t));
    if (!pts) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    size_t n = copy_points(pts, GEO_TRACK_MAX);

    const char *hdr =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document>\n"
        "<name>GhostWatch RF &amp; GNSS Sentinel Map</name>\n"
        "<Style id=\"trk\"><LineStyle><color>ff38bdf8</color><width>3</width></LineStyle>"
        "<PolyStyle><color>5510b981</color></PolyStyle></Style>\n"
        "<Style id=\"alrt\"><IconStyle><color>ff4444ef</color><scale>1.2</scale></IconStyle></Style>\n"
        "<Style id=\"drn\"><IconStyle><color>ff0b9ef5</color><scale>1.2</scale></IconStyle></Style>\n";
    httpd_resp_sendstr_chunk(req, hdr);

    char buf[384];
    if (n > 0) {
        /* 3D Extruded Path: altitude represents 2.4 GHz ED noise delta + threat score! */
        httpd_resp_sendstr_chunk(req,
            "<Placemark><name>2.4 GHz RF &amp; GNSS Path (Height = ED Noise + Threat)</name>"
            "<styleUrl>#trk</styleUrl><LineString><extrude>1</extrude><tessellate>1</tessellate>"
            "<altitudeMode>relativeToGround</altitudeMode><coordinates>\n");
        for (size_t i = 0; i < n; i++) {
            float h = 5.0f + (pts[i].ed_delta_db > 0 ? pts[i].ed_delta_db * 3.0f : 0.0f)
                           + (float)pts[i].threat_score * 0.5f;
            snprintf(buf, sizeof(buf), "%.6f,%.6f,%.1f\n", pts[i].lon, pts[i].lat, h);
            httpd_resp_sendstr_chunk(req, buf);
        }
        httpd_resp_sendstr_chunk(req, "</coordinates></LineString></Placemark>\n");

        /* Threat / Anomaly Pins */
        for (size_t i = 0; i < n; i++) {
            if (pts[i].threat_level >= THREAT_WARNING) {
                snprintf(buf, sizeof(buf),
                    "<Placemark><name>%s (%u/100)</name><styleUrl>#alrt</styleUrl>"
                    "<description>Up:%lus Flags:0x%02lX WiFi:%u 802.15.4:%u BLE:%u ED:+%.1fdB</description>"
                    "<Point><coordinates>%.6f,%.6f,10</coordinates></Point></Placemark>\n",
                    fusion_level_name((ghostwatch_threat_level_t)pts[i].threat_level),
                    pts[i].threat_score, (unsigned long)pts[i].uptime_s,
                    (unsigned long)pts[i].flags, pts[i].wifi_cnt, pts[i].i154_cnt, pts[i].ble_cnt,
                    pts[i].ed_delta_db, pts[i].lon, pts[i].lat);
                httpd_resp_sendstr_chunk(req, buf);
            }
        }
    }

    /* Active Drone Remote ID Tracks */
    if (drones) {
        for (uint8_t i = 0; i < drones->count; i++) {
            const drone_track_t *d = &drones->tracks[i];
            if (!d->has_location) continue;
            snprintf(buf, sizeof(buf),
                "<Placemark><name>DRONE %s</name><styleUrl>#drn</styleUrl>"
                "<description>Type:%s Speed:%.1fm/s AGL:%.1fm RSSI:%ddBm</description>"
                "<Point><altitudeMode>relativeToGround</altitudeMode>"
                "<coordinates>%.6f,%.6f,%.1f</coordinates></Point></Placemark>\n",
                d->uas_id, drone_ua_type_name(d->ua_type), d->speed_mps,
                d->height_agl_m, d->rssi_dbm, d->lon_deg, d->lat_deg,
                d->height_agl_m > 0 ? d->height_agl_m : 30.0f);
            httpd_resp_sendstr_chunk(req, buf);
        }
    }

    httpd_resp_sendstr_chunk(req, "</Document></kml>\n");
    httpd_resp_sendstr_chunk(req, NULL);
    free(pts);
    return ESP_OK;
}

esp_err_t geo_export_send_geojson(httpd_req_t *req, const drone_snapshot_t *drones, const rf_snapshot_t *rf)
{
    (void)rf;
    httpd_resp_set_type(req, "application/geo+json");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"ghostwatch_map.geojson\"");

    geo_track_pt_t *pts = (geo_track_pt_t *)malloc(GEO_TRACK_MAX * sizeof(geo_track_pt_t));
    if (!pts) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    size_t n = copy_points(pts, GEO_TRACK_MAX);

    httpd_resp_sendstr_chunk(req, "{\"type\":\"FeatureCollection\",\"features\":[");
    char buf[384];
    bool first = true;

    for (size_t i = 0; i < n; i++) {
        snprintf(buf, sizeof(buf),
            "%s{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[%.6f,%.6f,%.1f]},"
            "\"properties\":{\"kind\":\"telemetry\",\"up_s\":%lu,\"level\":\"%s\",\"score\":%u,"
            "\"wifi\":%u,\"i154\":%u,\"ble\":%u,\"ed_delta_db\":%.1f,\"flags\":%lu}}",
            first ? "" : ",",
            pts[i].lon, pts[i].lat, pts[i].alt_m,
            (unsigned long)pts[i].uptime_s,
            fusion_level_name((ghostwatch_threat_level_t)pts[i].threat_level),
            pts[i].threat_score, pts[i].wifi_cnt, pts[i].i154_cnt, pts[i].ble_cnt,
            pts[i].ed_delta_db, (unsigned long)pts[i].flags);
        httpd_resp_sendstr_chunk(req, buf);
        first = false;
    }

    if (drones) {
        for (uint8_t i = 0; i < drones->count; i++) {
            const drone_track_t *d = &drones->tracks[i];
            if (!d->has_location) continue;
            snprintf(buf, sizeof(buf),
                "%s{\"type\":\"Feature\",\"geometry\":{\"type\":\"Point\",\"coordinates\":[%.6f,%.6f,%.1f]},"
                "\"properties\":{\"kind\":\"drone\",\"uas_id\":\"%s\",\"type\":\"%s\","
                "\"speed_mps\":%.1f,\"agl_m\":%.1f,\"rssi\":%d}}",
                first ? "" : ",",
                d->lon_deg, d->lat_deg, d->alt_m, d->uas_id, drone_ua_type_name(d->ua_type),
                d->speed_mps, d->height_agl_m, d->rssi_dbm);
            httpd_resp_sendstr_chunk(req, buf);
            first = false;
        }
    }

    httpd_resp_sendstr_chunk(req, "]}\n");
    httpd_resp_sendstr_chunk(req, NULL);
    free(pts);
    return ESP_OK;
}

esp_err_t geo_export_send_wigle(httpd_req_t *req, const gnss_state_t *gnss, const rf_snapshot_t *rf)
{
    httpd_resp_set_type(req, "text/csv; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"ghostwatch_wigle.csv\"");

    httpd_resp_sendstr_chunk(req,
        "WigleWifi-1.4,appRelease=3.0,model=GhostWatch-C6,release=3.0,device=GhostWatch,"
        "display=WebUI,board=ESP32-C6,brand=AnubisDarkwatch\n"
        "MAC,SSID,AuthMode,FirstSeen,Channel,RSSI,CurrentLatitude,CurrentLongitude,"
        "AltitudeMeters,AccuracyMeters,Type\n");

    char ts[32] = "1970-01-01 00:00:00";
    time_t now_t = time(NULL);
    if (now_t > 1700000000) {
        struct tm tm_utc;
        gmtime_r(&now_t, &tm_utc);
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_utc);
    }

    double lat = (gnss && gnss->has_fix) ? gnss->lat_deg : 0.0;
    double lon = (gnss && gnss->has_fix) ? gnss->lon_deg : 0.0;
    float  alt = (gnss && gnss->has_fix) ? gnss->alt_m   : 0.0f;

    char line[220];
    if (rf) {
        for (uint8_t i = 0; i < rf->anchor_count; i++) {
            const rf_anchor_t *a = &rf->anchors[i];
            if (a->type != RF_ANCHOR_WIFI_BSSID && a->type != RF_ANCHOR_BLE_STATIC) continue;
            uint64_t id = a->id;
            const char *kind = (a->type == RF_ANCHOR_WIFI_BSSID) ? "WIFI" : "BLE";
            const char *auth = (a->type == RF_ANCHOR_WIFI_BSSID)
                             ? (a->is_wifi6_he ? "[WPA2-PSK-CCMP][HE]" : "[ESS]")
                             : "[BLE]";
            snprintf(line, sizeof(line),
                "%02X:%02X:%02X:%02X:%02X:%02X,,%s,%s,%u,%d,%.6f,%.6f,%.1f,10.0,%s\n",
                (unsigned)((id >> 40) & 0xFFU), (unsigned)((id >> 32) & 0xFFU),
                (unsigned)((id >> 24) & 0xFFU), (unsigned)((id >> 16) & 0xFFU),
                (unsigned)((id >> 8)  & 0xFFU), (unsigned)(id & 0xFFU),
                auth, ts, (unsigned)a->channel, (int)a->rssi_dbm,
                lat, lon, alt, kind);
            httpd_resp_sendstr_chunk(req, line);
        }
    }

    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}
