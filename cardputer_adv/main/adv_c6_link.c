#include "adv_c6_link.h"

#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "adv_c6";

static gw_state_t *s_st = NULL;
static SemaphoreHandle_t s_mtx = NULL;
static volatile gw_uart_preset_t s_preset = GW_UART_AUTO;
static volatile gw_uart_preset_t s_active = GW_UART_EXT_13_15;
static volatile bool s_reconfig = true;

typedef struct {
    int tx;
    int rx;
    const char *name;
} uart_pair_t;

static const uart_pair_t s_pairs[GW_UART_MODE_COUNT] = {
    [GW_UART_AUTO]      = {13, 15, "AUTO"},
    [GW_UART_EXT_13_15] = {13, 15, "EXT 13/15"},
    [GW_UART_EXT_15_13] = {15, 13, "EXT 15/13"},
    [GW_UART_GROVE_2_1] = {2,  1,  "GRV 2/1"},
    [GW_UART_GROVE_1_2] = {1,  2,  "GRV 1/2"},
};

const char *adv_c6_uart_name(gw_uart_preset_t preset)
{
    if (preset >= GW_UART_MODE_COUNT) return "AUTO";
    return s_pairs[preset].name;
}

void adv_c6_link_set_preset(gw_uart_preset_t preset)
{
    if (preset >= GW_UART_MODE_COUNT) preset = GW_UART_AUTO;
    s_preset = preset;
    if (preset != GW_UART_AUTO) {
        s_active = preset;
    }
    s_reconfig = true;
}

static void apply_uart_pins(gw_uart_preset_t pair_id)
{
    if (pair_id == GW_UART_AUTO || pair_id >= GW_UART_MODE_COUNT) {
        pair_id = GW_UART_EXT_13_15;
    }
    int tx = s_pairs[pair_id].tx;
    int rx = s_pairs[pair_id].rx;
    uart_flush_input(UART_NUM_1);
    uart_set_pin(UART_NUM_1, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    s_active = pair_id;
    if (s_st && s_mtx && xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_st->uart_preset = s_preset;
        s_st->uart_active = pair_id;
        xSemaphoreGive(s_mtx);
    }
    ESP_LOGI(TAG, "UART1 listening on %s (TX=%d RX=%d @ 115200)", s_pairs[pair_id].name, tx, rx);
}

void adv_c6_link_send_cmd(const char *cmd)
{
    if (!cmd || !*cmd) return;
    uart_write_bytes(UART_NUM_1, cmd, strlen(cmd));
    if (cmd[strlen(cmd) - 1] != '\n') {
        uart_write_bytes(UART_NUM_1, "\n", 1);
    }
}

/* Split CSV line into tokens in-place (preserving empty fields) */
static int split_csv(char *s, char **out, int max_tok)
{
    int n = 0;
    char *p = s;
    while (n < max_tok) {
        out[n++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = '\0';
        p = c + 1;
    }
    return n;
}

static void parse_frame(char *line)
{
    uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000);
    char *tag = NULL;

    if ((tag = strstr(line, "$SS,")) != NULL) {
        char *f[24];
        int nf = split_csv(tag + 4, f, 24);
        if (nf < 18) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        gw_state_t *s = s_st;
        s->c6_connected = true;
        s->c6_last_rx_ms = now_ms;
        s->level = (uint8_t)atoi(f[0]);
        s->score = (uint8_t)atoi(f[1]);
        s->flags = (uint32_t)strtoul(f[2], NULL, 16);
        uint8_t bar = s->score > 75 ? s->score : 75;
        s->s_rf  = (s->flags & 0x01U) ? bar : 0;
        s->s_kin = (s->flags & 0x02U) ? bar : 0;
        s->s_snr = (s->flags & 0x04U) ? bar : 0;
        s->s_clk = (s->flags & 0x08U) ? bar : 0;
        s->s_con = (s->flags & 0x10U) ? bar : 0;
        s->s_jam = (s->flags & 0x20U) ? bar : 0;
        s->sats = (uint8_t)atoi(f[3]);
        s->has_fix = (s->sats >= 4);
        s->snr_mean = atoi(f[4]) / 10.0f;
        s->wifi_cnt = (uint16_t)atoi(f[5]);
        s->i154_cnt = (uint16_t)atoi(f[6]);
        s->ble_cnt  = (uint16_t)atoi(f[7]);
        s->drone_cnt = (uint8_t)atoi(f[8]);
        s->shadow_cnt = (uint8_t)atoi(f[9]);
        s->csi_mot = (uint8_t)atoi(f[10]);
        s->csi_alert = (atoi(f[11]) != 0);
        s->jacc_pct = (uint8_t)atoi(f[12]);
        s->disp_m = (float)atoi(f[13]);
        s->ed_delta_db = atoi(f[14]) / 10.0f;
        snprintf(s->sim_mode, sizeof(s->sim_mode), "%s", f[15]);
        s->ap_on = (atoi(f[16]) != 0);
        snprintf(s->led_mode, sizeof(s->led_mode), "%s", f[17]);
        if (nf >= 20 && strcmp(f[18], "-") != 0) {
            snprintf(s->drone_top.uas_id, sizeof(s->drone_top.uas_id), "%s", f[18]);
            s->drone_top.dist_m = (int16_t)atoi(f[19]);
        } else if (s->drone_cnt == 0) {
            s->drone_top.uas_id[0] = '\0';
        }
        if (nf >= 21) {
            snprintf(s->summary, sizeof(s->summary), "%s", f[20]);
        }
        if (s->csi_hist_len < GW_MAX_HIST) {
            s->csi_hist[s->csi_hist_len++] = s->csi_mot;
        } else {
            memmove(s->csi_hist, s->csi_hist + 1, GW_MAX_HIST - 1);
            s->csi_hist[GW_MAX_HIST - 1] = s->csi_mot;
        }
        xSemaphoreGive(s_mtx);
    } else if ((tag = strstr(line, "$ED,")) != NULL) {
        char *f[18];
        int nf = split_csv(tag + 4, f, 18);
        if (nf < 16) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        int8_t pk = -100;
        for (int i = 0; i < 16; i++) {
            int v = atoi(f[i]);
            if (v < -100) v = -100;
            if (v > 0) v = 0;
            s_st->ed_dbm[i] = (int8_t)v;
            if (v > pk) pk = (int8_t)v;
        }
        s_st->ed_peak_dbm = pk;
        s_st->c6_connected = true;
        s_st->c6_last_rx_ms = now_ms;
        xSemaphoreGive(s_mtx);
    } else if ((tag = strstr(line, "$EB,")) != NULL) {
        char *f[18];
        int nf = split_csv(tag + 4, f, 18);
        if (nf < 16) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        for (int i = 0; i < 16; i++) {
            s_st->ed_base[i] = (float)atoi(f[i]);
        }
        xSemaphoreGive(s_mtx);
    } else if ((tag = strstr(line, "$SK,")) != NULL) {
        char *f[16];
        int nf = split_csv(tag + 4, f, 16);
        if (nf < 1) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        uint8_t cnt = 0;
        for (int i = 1; i < nf && cnt < GW_MAX_SATS; i++) {
            char c = 'G';
            unsigned prn = 0, az = 0;
            int el = 0, snr = 0;
            if (sscanf(f[i], "%c:%u:%d:%u:%d", &c, &prn, &el, &az, &snr) == 5) {
                s_st->sky_sats[cnt].constell = c;
                s_st->sky_sats[cnt].prn = (uint8_t)prn;
                s_st->sky_sats[cnt].el = (int8_t)el;
                s_st->sky_sats[cnt].az = (uint16_t)(az % 360);
                s_st->sky_sats[cnt].snr = (uint8_t)(snr < 0 ? 0 : snr);
                cnt++;
            }
        }
        s_st->sky_cnt = cnt;
        xSemaphoreGive(s_mtx);
    } else if ((tag = strstr(line, "$EX,")) != NULL) {
        char *f[24];
        int nf = split_csv(tag + 4, f, 24);
        if (nf < 13) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        gw_state_t *s = s_st;
        if (strcmp(f[0], "-") == 0) s->zone_name[0] = '\0';
        else snprintf(s->zone_name, sizeof(s->zone_name), "%s", f[0]);
        s->zone_pct = (uint8_t)atoi(f[1]);
        s->zone_conflict = (atoi(f[2]) != 0);
        s->sentry_state = (uint8_t)atoi(f[3]);
        s->breach_cnt = (uint16_t)atoi(f[4]);
        s->cam_suspects = (uint8_t)atoi(f[5]);
        s->top_cam_score = (uint8_t)atoi(f[6]);
        s->fox_active = (atoi(f[7]) != 0);
        s->fox_rssi = (int8_t)atoi(f[8]);
        s->fox_peak = (int8_t)atoi(f[9]);
        s->fox_pps = (uint16_t)atoi(f[10]);
        if (strcmp(f[11], "-") == 0) s->fox_label[0] = '\0';
        else snprintf(s->fox_label, sizeof(s->fox_label), "%s", f[11]);
        if (strcmp(f[12], "-") == 0) s->fox_mac[0] = '\0';
        else snprintf(s->fox_mac, sizeof(s->fox_mac), "%s", f[12]);
        if (nf >= 14) s->zone_saved_cnt = (uint8_t)atoi(f[13]);
        if (nf >= 22) {
            s->csi_state    = (uint8_t)atoi(f[14]);
            s->csi_cal_pct  = (uint8_t)atoi(f[15]);
            s->csi_rel      = (uint8_t)atoi(f[16]);
            s->csi_presence = (atoi(f[17]) != 0);
            s->csi_targets  = (uint8_t)atoi(f[18]);
            s->csi_amp      = (uint8_t)atoi(f[19]);
            s->csi_phase    = (uint8_t)atoi(f[20]);
            s->csi_corr     = (uint8_t)atoi(f[21]);
        }
        if (nf >= 23) {
            unsigned p0 = 0, p1 = 0, p2 = 0, p3 = 0;
            if (sscanf(f[22], "%u:%u:%u:%u", &p0, &p1, &p2, &p3) == 4) {
                s->csi_path_sc[0] = (uint8_t)p0;
                s->csi_path_sc[1] = (uint8_t)p1;
                s->csi_path_sc[2] = (uint8_t)p2;
                s->csi_path_sc[3] = (uint8_t)p3;
            }
        }
        s->csi_s3_active = false;
        s->c6_connected = true;
        s->c6_last_rx_ms = now_ms;
        xSemaphoreGive(s_mtx);
    } else if ((tag = strstr(line, "$FX,")) != NULL) {
        char *f[10];
        int nf = split_csv(tag + 4, f, 10);
        if (nf < 7) return;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;
        s_st->fox_active = (atoi(f[0]) != 0);
        s_st->fox_rssi = (int8_t)atoi(f[1]);
        s_st->fox_peak = (int8_t)atoi(f[2]);
        s_st->fox_pps = (uint16_t)atoi(f[3]);
        snprintf(s_st->fox_label, sizeof(s_st->fox_label), "%s", f[5]);
        snprintf(s_st->fox_mac, sizeof(s_st->fox_mac), "%s", f[6]);
        s_st->c6_connected = true;
        s_st->c6_last_rx_ms = now_ms;
        xSemaphoreGive(s_mtx);
    }
}

static void c6_rx_task(void *arg)
{
    (void)arg;
    uint8_t rx[128];
    char line[256];
    size_t lpos = 0;
    uint64_t last_probe_ms = (uint64_t)(esp_timer_get_time() / 1000);
    gw_uart_preset_t probe_idx = GW_UART_EXT_13_15;

    apply_uart_pins(probe_idx);
    s_reconfig = false;

    while (1) {
        if (s_reconfig) {
            s_reconfig = false;
            if (s_preset == GW_UART_AUTO) {
                probe_idx = GW_UART_EXT_13_15;
                apply_uart_pins(probe_idx);
            } else {
                apply_uart_pins(s_preset);
            }
            last_probe_ms = (uint64_t)(esp_timer_get_time() / 1000);
            lpos = 0;
        }

        int n = uart_read_bytes(UART_NUM_1, rx, sizeof(rx), pdMS_TO_TICKS(80));
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                char c = (char)rx[i];
                if (c == '\n' || c == '\r') {
                    if (lpos > 0) {
                        line[lpos] = '\0';
                        parse_frame(line);
                        lpos = 0;
                    }
                } else if (lpos < sizeof(line) - 1 && c >= 32 && c < 127) {
                    line[lpos++] = c;
                }
            }
        }

        uint64_t now_ms = (uint64_t)(esp_timer_get_time() / 1000);
        bool connected = false;
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(30)) == pdTRUE) {
            if (s_st->c6_connected && (now_ms - s_st->c6_last_rx_ms) > 5500ULL) {
                s_st->c6_connected = false;
                ESP_LOGW(TAG, "C6 board timeout — returning to Standalone mode");
            }
            connected = s_st->c6_connected;
            xSemaphoreGive(s_mtx);
        }

        /* Auto-probe pin pairs when disconnected */
        if (!connected && s_preset == GW_UART_AUTO && (now_ms - last_probe_ms) >= 3500ULL) {
            last_probe_ms = now_ms;
            probe_idx = (gw_uart_preset_t)((probe_idx % (GW_UART_MODE_COUNT - 1)) + 1);
            apply_uart_pins(probe_idx);
            lpos = 0;
        }
    }
}

esp_err_t adv_c6_link_init(gw_state_t *state, SemaphoreHandle_t mutex)
{
    s_st = state;
    s_mtx = mutex;

    uart_config_t ucfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(UART_NUM_1, 2048, 512, 0, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    uart_param_config(UART_NUM_1, &ucfg);

    xTaskCreate(c6_rx_task, "c6_link", 4096, NULL, 5, NULL);
    return ESP_OK;
}
