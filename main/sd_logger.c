#include "sd_logger.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sd_log";
static const char *MOUNT_POINT = "/sdcard";

static bool s_mounted = false;
static sdmmc_card_t *s_card = NULL;
static char s_session_path[64] = "RAM-ONLY";
static SemaphoreHandle_t s_log_mutex = NULL;

static ghostwatch_log_entry_t s_ring[LOG_RING_MAX];
static size_t s_ring_head = 0;
static size_t s_ring_count = 0;
static uint32_t s_last_alert_flags = 0;
static uint32_t s_last_alert_uptime = 0;

esp_err_t sd_logger_init(void)
{
    if (!s_log_mutex) {
        s_log_mutex = xSemaphoreCreateMutex();
    }

    const ghostwatch_config_t *cfg = board_config_get();
    if (cfg->sd_cs_pin < 0 || cfg->sd_clk_pin < 0 || cfg->sd_mosi_pin < 0 || cfg->sd_miso_pin < 0) {
        ESP_LOGW(TAG, "MicroSD disabled by pinout; using RAM ring buffer");
        return ESP_OK;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = 12000;

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = cfg->sd_mosi_pin,
        .miso_io_num = cfg->sd_miso_pin,
        .sclk_io_num = cfg->sd_clk_pin,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4000,
    };

    esp_err_t err = spi_bus_initialize(host.slot, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "SPI bus init failed (%s); falling back to RAM-only logging", esp_err_to_name(err));
        return err;
    }

    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_cfg.gpio_cs = (gpio_num_t)cfg->sd_cs_pin;
    slot_cfg.host_id = host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };

    err = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "No MicroSD mounted (%s) - running in RAM ring-buffer mode", esp_err_to_name(err));
        return err;
    }

    s_mounted = true;
    mkdir("/sdcard/GHOSTWATCH", 0755);

    /* Pick next unused session filename */
    for (int idx = 1; idx < 9999; idx++) {
        snprintf(s_session_path, sizeof(s_session_path), "/sdcard/GHOSTWATCH/gw_%04d.jsonl", idx);
        struct stat st;
        if (stat(s_session_path, &st) != 0) {
            break;
        }
    }

    /* Ensure alerts.csv header exists */
    struct stat st;
    if (stat("/sdcard/GHOSTWATCH/alerts.csv", &st) != 0) {
        FILE *f = fopen("/sdcard/GHOSTWATCH/alerts.csv", "w");
        if (f) {
            fprintf(f, "uptime_s,utc_sec,level,score,flags_hex,lat,lon,rf_jaccard,ed_delta_db,summary\n");
            fclose(f);
        }
    }

    ESP_LOGI(TAG, "MicroSD mounted! Session log: %s", s_session_path);
    return ESP_OK;
}

bool sd_logger_is_mounted(void)
{
    return s_mounted;
}

const char *sd_logger_session_path(void)
{
    return s_session_path;
}

void sd_logger_record(uint64_t now_ms,
                      const gnss_state_t *gnss,
                      const rf_snapshot_t *rf,
                      const ghostwatch_report_t *rep)
{
    if (!gnss || !rf || !rep) return;

    uint32_t up_s = (uint32_t)(now_ms / 1000ULL);
    bool is_alert = (rep->level >= THREAT_WARNING) || (rep->alert_flags != ALERT_NONE);
    bool should_push_alert = is_alert &&
        ((rep->alert_flags != s_last_alert_flags) || (up_s >= s_last_alert_uptime + 5U));

    if (should_push_alert && s_log_mutex && xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        ghostwatch_log_entry_t *e = &s_ring[s_ring_head];
        e->uptime_s = up_s;
        e->utc_sec = gnss->utc_time_sec;
        e->level = (uint8_t)rep->level;
        e->score = rep->fused_score;
        e->flags = rep->alert_flags;
        e->lat = gnss->lat_deg;
        e->lon = gnss->lon_deg;
        e->rf_jaccard = rep->rf_jaccard;
        e->ed_delta_db = rf->ed_mean_delta_db;
        strncpy(e->summary, rep->summary, sizeof(e->summary) - 1);
        e->summary[sizeof(e->summary) - 1] = '\0';

        s_ring_head = (s_ring_head + 1U) % LOG_RING_MAX;
        if (s_ring_count < LOG_RING_MAX) s_ring_count++;
        s_last_alert_flags = rep->alert_flags;
        s_last_alert_uptime = up_s;
        xSemaphoreGive(s_log_mutex);
    }

    if (!s_mounted) return;

    /* Append structured JSONL telemetry every 2s or immediately on alert */
    if (should_push_alert || (up_s % 2U == 0U)) {
        FILE *f = fopen(s_session_path, "a");
        if (f) {
            fprintf(f,
                    "{\"t\":%lu,\"utc\":%lu,\"fix\":%d,\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,"
                    "\"sats\":%u,\"snr\":%.1f,\"snr_sd\":%.2f,\"wifi\":%u,\"i154\":%u,"
                    "\"jacc\":%.2f,\"disp\":%.1f,\"ed_d\":%.1f,\"lvl\":\"%s\",\"sc\":%u,\"flg\":%lu}\n",
                    (unsigned long)up_s, (unsigned long)gnss->utc_time_sec, gnss->has_fix ? 1 : 0,
                    gnss->lat_deg, gnss->lon_deg, gnss->alt_m,
                    gnss->tracked_with_snr, gnss->snr_mean, gnss->snr_stddev,
                    rf->wifi_count, rf->ieee154_count,
                    rep->rf_jaccard, rep->gps_disp_from_ref_m, rf->ed_mean_delta_db,
                    fusion_level_name(rep->level), rep->fused_score, (unsigned long)rep->alert_flags);
            fclose(f);
        }
    }

    if (should_push_alert) {
        FILE *af = fopen("/sdcard/GHOSTWATCH/alerts.csv", "a");
        if (af) {
            fprintf(af, "%lu,%lu,%s,%u,0x%02lX,%.6f,%.6f,%.2f,%.1f,\"%s\"\n",
                    (unsigned long)up_s, (unsigned long)gnss->utc_time_sec,
                    fusion_level_name(rep->level), rep->fused_score,
                    (unsigned long)rep->alert_flags, gnss->lat_deg, gnss->lon_deg,
                    rep->rf_jaccard, rf->ed_mean_delta_db, rep->summary);
            fclose(af);
        }
    }
}

void sd_logger_record_csi_breach(uint32_t uptime_s, uint8_t motion_score, uint8_t thresh)
{
    if (!s_mounted) return;
    struct stat st;
    bool need_hdr = (stat("/sdcard/GHOSTWATCH/sentry_breaches.csv", &st) != 0);
    FILE *f = fopen("/sdcard/GHOSTWATCH/sentry_breaches.csv", "a");
    if (!f) return;
    if (need_hdr) {
        fprintf(f, "uptime_s,motion_score,tripwire_thresh\n");
    }
    fprintf(f, "%lu,%u,%u\n", (unsigned long)uptime_s, motion_score, thresh);
    fclose(f);
}

size_t sd_logger_get_recent_alerts(ghostwatch_log_entry_t *out, size_t max_entries)
{
    if (!out || max_entries == 0 || !s_log_mutex) return 0;
    size_t copied = 0;
    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        size_t start = (s_ring_count < LOG_RING_MAX) ? 0 : s_ring_head;
        size_t to_copy = (s_ring_count < max_entries) ? s_ring_count : max_entries;
        size_t skip = s_ring_count - to_copy;
        for (size_t i = 0; i < to_copy; i++) {
            size_t idx = (start + skip + i) % LOG_RING_MAX;
            out[copied++] = s_ring[idx];
        }
        xSemaphoreGive(s_log_mutex);
    }
    return copied;
}
