#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "ble_scanner.h"
#include "board_config.h"
#include "cam_foxhunt.h"
#include "cli.h"
#include "csi_radar.h"
#include "drone_rid.h"
#include "flipper_bridge.h"
#include "fusion_engine.h"
#include "geo_export.h"
#include "gnss_parser.h"
#include "led_status.h"
#include "rf_scanner.h"
#include "rf_zones.h"
#include "sd_logger.h"
#include "shadow_detector.h"
#include "ghostwatch_app.h"
#include "spoof_sim.h"
#include "web_ui.h"

static const char *TAG = "ghostwatch";

static SemaphoreHandle_t     s_app_mutex = NULL;
static gnss_state_t          s_gnss;
static fusion_ctx_t          s_fusion;
static ghostwatch_telemetry_t s_latest;
static volatile bool         s_stream_on = false;

static uint64_t now_ms_u64(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

void ghostwatch_get_telemetry(ghostwatch_telemetry_t *out)
{
    if (!out) return;
    if (s_app_mutex && xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        *out = s_latest;
        xSemaphoreGive(s_app_mutex);
    } else {
        memset(out, 0, sizeof(*out));
    }
}

void ghostwatch_set_sim_mode(ghostwatch_sim_mode_t mode)
{
    if (s_app_mutex && xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        spoof_sim_set_mode(mode);
        gnss_parser_init(&s_gnss);
        fusion_init(&s_fusion);
        xSemaphoreGive(s_app_mutex);
    }
}

void ghostwatch_reset_baseline(void)
{
    if (s_app_mutex && xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        fusion_init(&s_fusion);
        xSemaphoreGive(s_app_mutex);
    }
}

void ghostwatch_set_stream(bool enable)
{
    s_stream_on = enable;
}

bool ghostwatch_get_stream(void)
{
    return s_stream_on;
}

esp_err_t ghostwatch_save_rf_zone(const char *name)
{
    rf_snapshot_t *rf = (rf_snapshot_t *)malloc(sizeof(*rf));
    if (!rf) return ESP_ERR_NO_MEM;
    rf_scanner_get_snapshot(rf);

    bool has_gps = false;
    double lat = 0.0, lon = 0.0;
    if (s_app_mutex && xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        has_gps = s_gnss.has_fix && (spoof_sim_get_mode() == SIM_MODE_OFF);
        lat = s_gnss.lat_deg;
        lon = s_gnss.lon_deg;
        xSemaphoreGive(s_app_mutex);
    }

    esp_err_t err = (name && name[0])
        ? rf_zones_save(name, rf, has_gps, lat, lon)
        : rf_zones_save_auto(rf, has_gps, lat, lon, NULL, 0);
    free(rf);
    return err;
}

/* Reads live NMEA lines from Rabbit-Labs GPS/GNSS module over UART1 */
static void gps_uart_task(void *arg)
{
    (void)arg;
    const ghostwatch_config_t *cfg = board_config_get();
    if (cfg->gps_rx_pin < 0) {
        ESP_LOGW(TAG, "GPS UART disabled (gps_rx=-1)");
        vTaskDelete(NULL);
        return;
    }

    uart_port_t port = (uart_port_t)cfg->gps_uart_num;
    uart_config_t ucfg = {
        .baud_rate = cfg->gps_baud,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(port, 2048, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(port, &ucfg));
    ESP_ERROR_CHECK(uart_set_pin(port,
                                 cfg->gps_tx_pin >= 0 ? cfg->gps_tx_pin : UART_PIN_NO_CHANGE,
                                 cfg->gps_rx_pin,
                                 UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE));

    ESP_LOGI(TAG, "Listening for Rabbit-Labs GNSS on UART%d (RX=GPIO%d TX=GPIO%d @ %ld bps)",
             port, cfg->gps_rx_pin, cfg->gps_tx_pin, (long)cfg->gps_baud);

    uint8_t rx_buf[128];
    char line[128];
    size_t lpos = 0;

    while (1) {
        int n = uart_read_bytes(port, rx_buf, sizeof(rx_buf), pdMS_TO_TICKS(100));
        if (n <= 0) continue;

        if (spoof_sim_get_mode() != SIM_MODE_OFF) continue;

        uint64_t now = now_ms_u64();
        for (int i = 0; i < n; i++) {
            char c = (char)rx_buf[i];
            if (c == '$') {
                lpos = 0;
                line[lpos++] = c;
            } else if (c == '\n' || c == '\r') {
                if (lpos > 6) {
                    line[lpos] = '\0';
                    if (xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
                        gnss_parser_feed_line(&s_gnss, line, now);
                        xSemaphoreGive(s_app_mutex);
                    }
                }
                lpos = 0;
            } else if (lpos > 0 && lpos < sizeof(line) - 1) {
                line[lpos++] = c;
            }
        }
    }
}

/* Main 1 Hz multi-sensor fusion & 2 Hz RGB LED / Foxhunt Geiger loop */
static void sentinel_loop_task(void *arg)
{
    (void)arg;
    uint32_t half_ticks = 0;
    /* Keep multi-KB snapshots off the FreeRTOS task stack */
    static rf_snapshot_t rf_snap;
    static ghostwatch_report_t report;
    static drone_snapshot_t drone_snap;
    static csi_radar_snapshot_t csi_snap;
    static shadow_snapshot_t shadow_snap;
    static rf_zone_snapshot_t zone_snap;
    static cam_foxhunt_snapshot_t cam_snap;

    while (1) {
        half_ticks++;
        uint64_t now = now_ms_u64();

        if ((half_ticks & 1U) == 1U) {
            rf_scanner_get_snapshot(&rf_snap);
            csi_radar_tick_1hz();
            csi_radar_get_snapshot(&csi_snap);
            cam_foxhunt_tick_1hz(now);
            cam_foxhunt_get_snapshot(&cam_snap, now);

            const ghostwatch_config_t *cfg = board_config_get();
            fusion_thresholds_t thr = {
                .anchor_move_m = cfg->anchor_move_m,
                .max_speed_mps = cfg->max_speed_mps,
                .jam_delta_db  = cfg->jam_delta_db,
            };

            if (xSemaphoreTake(s_app_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                if (spoof_sim_get_mode() != SIM_MODE_OFF) {
                    spoof_sim_step_1hz(&s_gnss, now);
                }
                gnss_parser_update_stats(&s_gnss, now);
                shadow_detector_update_gps(s_gnss.has_fix, s_gnss.lat_deg, s_gnss.lon_deg, now);
                fusion_evaluate(&s_fusion, &s_gnss, &rf_snap, &thr, now, &report);
                shadow_detector_update_rf_stop(s_gnss.has_fix, report.rf_jaccard, rf_snap.wifi_count, now);

                rf_zones_evaluate(&rf_snap, s_gnss.has_fix, s_gnss.lat_deg, s_gnss.lon_deg, &zone_snap);
                if (zone_snap.gps_conflict) {
                    report.alert_flags |= ALERT_RF_ANCHOR_SPOOF;
                    if (report.rf_disagree_score < 88) report.rf_disagree_score = 88;
                    if (report.fused_score < 88) report.fused_score = 88;
                    report.level = THREAT_CRITICAL;
                    snprintf(report.summary, sizeof(report.summary),
                             "ZONE '%s' GPS SPOOF (%.0fm)",
                             zone_snap.matched_name, zone_snap.gps_conflict_m);
                }

                drone_rid_get_snapshot(&drone_snap, s_gnss.has_fix, s_gnss.lat_deg, s_gnss.lon_deg, now);
                shadow_detector_get_snapshot(&shadow_snap, now);

                s_latest.uptime_ms = now;
                s_latest.gnss = s_gnss;
                s_latest.rf = rf_snap;
                s_latest.report = report;
                s_latest.drones = drone_snap;
                s_latest.csi = csi_snap;
                s_latest.shadows = shadow_snap;
                s_latest.zones = zone_snap;
                s_latest.camfox = cam_snap;
                s_latest.sim_mode = spoof_sim_get_mode();
                xSemaphoreGive(s_app_mutex);
            }

            sd_logger_record(now, &s_latest.gnss, &s_latest.rf, &s_latest.report);
            geo_export_record(now, &s_latest.gnss, &s_latest.rf, &s_latest.report);
            flipper_bridge_publish(&s_latest);

            if (s_stream_on) {
                printf("[GW %lus] %-8s %3u | SV:%2u SNR:%4.1f | RF:%uW/%uZ/%uB J:%3.0f%% | DRN:%u SH:%u CAM:%u CSI:%u%s | ZN:%s | ED:+%.1fdB\n",
                       (unsigned long)(now / 1000ULL),
                       fusion_level_name(s_latest.report.level),
                       s_latest.report.fused_score,
                       s_latest.gnss.tracked_with_snr,
                       s_latest.gnss.snr_mean,
                       s_latest.rf.wifi_count,
                       s_latest.rf.ieee154_count,
                       s_latest.rf.ble_count,
                       s_latest.report.rf_jaccard * 100.0f,
                       s_latest.drones.count,
                       s_latest.shadows.suspect_count,
                       s_latest.camfox.suspect_count,
                       s_latest.csi.motion_score,
                       s_latest.csi.sentry_breach_active ? "!!" : (s_latest.csi.motion_alert ? "!" : ""),
                       s_latest.zones.matched ? s_latest.zones.matched_name : "-",
                       s_latest.rf.ed_mean_delta_db);
            }
        } else {
            /* Fast 2 Hz Foxhunt Geiger RSSI push when target is locked */
            flipper_bridge_publish_fox_fast(now);
        }

        /* 2 Hz RGB LED threat gauge update */
        led_status_update(&s_latest.report, &s_latest.gnss, &s_latest.rf, half_ticks);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    s_app_mutex = xSemaphoreCreateMutex();
    gnss_parser_init(&s_gnss);
    fusion_init(&s_fusion);
    drone_rid_init();
    shadow_detector_init();
    geo_export_init();

    ESP_LOGI(TAG, "=====================================================");
    ESP_LOGI(TAG, "  GhostWatch v3.0 | Tri-Band Tactical Sentinel    ");
    ESP_LOGI(TAG, "  GNSS Sentinel + CSI Sentry + RF Zones + Foxhunt    ");
    ESP_LOGI(TAG, "=====================================================");

    ESP_ERROR_CHECK(board_config_init());
    rf_zones_init();
    cam_foxhunt_init();
    led_status_init();
    sd_logger_init();

    const ghostwatch_config_t *cfg = board_config_get();
    ESP_ERROR_CHECK(rf_scanner_init(cfg->ap_autostart));
    csi_radar_init();
    ble_scanner_init();
    flipper_bridge_init();
    ESP_ERROR_CHECK(web_ui_init());
    ESP_ERROR_CHECK(cli_init());

    xTaskCreate(gps_uart_task, "gps_uart", 4096, NULL, 6, NULL);
    xTaskCreate(sentinel_loop_task, "sentinel", 8192, NULL, 5, NULL);
}
