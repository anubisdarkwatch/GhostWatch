#include "drone_rid.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "fusion_engine.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t s_drone_mtx = NULL;
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static drone_track_t s_tracks[DRONE_MAX_TRACKS];
static uint32_t s_total_frames = 0;

static void lock_drones(void)
{
#ifdef ESP_PLATFORM
    if (s_drone_mtx) xSemaphoreTake(s_drone_mtx, pdMS_TO_TICKS(30));
#endif
}

static void unlock_drones(void)
{
#ifdef ESP_PLATFORM
    if (s_drone_mtx) xSemaphoreGive(s_drone_mtx);
#endif
}

void drone_rid_init(void)
{
    memset(s_tracks, 0, sizeof(s_tracks));
    s_total_frames = 0;
#ifdef ESP_PLATFORM
    if (!s_drone_mtx) {
        s_drone_mtx = xSemaphoreCreateMutex();
    }
#endif
}

static int32_t read_le32(const uint8_t *p)
{
    return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static drone_track_t *find_or_alloc_locked(const uint8_t mac[6], uint64_t now_ms)
{
    for (int i = 0; i < DRONE_MAX_TRACKS; i++) {
        if (s_tracks[i].valid && memcmp(s_tracks[i].mac, mac, 6) == 0) {
            return &s_tracks[i];
        }
    }
    int slot = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < DRONE_MAX_TRACKS; i++) {
        if (!s_tracks[i].valid) {
            slot = i;
            break;
        }
        if (s_tracks[i].last_seen_ms < oldest) {
            oldest = s_tracks[i].last_seen_ms;
            slot = i;
        }
    }
    if (slot < 0) slot = 0;
    drone_track_t *d = &s_tracks[slot];
    memset(d, 0, sizeof(*d));
    d->valid = true;
    memcpy(d->mac, mac, 6);
    snprintf(d->uas_id, sizeof(d->uas_id), "UAS-%02X%02X%02X", mac[3], mac[4], mac[5]);
    d->last_seen_ms = now_ms;
    return d;
}

static void parse_single_msg_locked(drone_track_t *d, const uint8_t msg[25])
{
    uint8_t msg_type = (msg[0] >> 4) & 0x0F;

    if (msg_type == 0x0) {
        /* Basic ID Message */
        d->ua_type = msg[1] & 0x0F;
        char id_buf[21];
        size_t len = 0;
        for (int i = 0; i < 20; i++) {
            uint8_t c = msg[2 + i];
            if (c == 0) break;
            if (c >= 32 && c < 127) {
                id_buf[len++] = (char)c;
            }
        }
        id_buf[len] = '\0';
        if (len >= 3) {
            strncpy(d->uas_id, id_buf, sizeof(d->uas_id) - 1);
            d->uas_id[sizeof(d->uas_id) - 1] = '\0';
        }
    } else if (msg_type == 0x1) {
        /* Location / Vector Message */
        uint8_t flags = msg[1];
        bool ew_dir = (flags & 0x02) != 0;
        bool spd_mult = (flags & 0x01) != 0;

        uint8_t raw_dir = msg[2];
        float dir = (float)raw_dir + (ew_dir ? 180.0f : 0.0f);
        if (dir >= 360.0f) dir -= 360.0f;

        uint8_t raw_spd = msg[3];
        float spd = spd_mult ? ((float)raw_spd * 0.75f + 255.0f * 0.25f) : ((float)raw_spd * 0.25f);

        int32_t lat_i = read_le32(&msg[5]);
        int32_t lon_i = read_le32(&msg[9]);
        double lat = (double)lat_i * 1e-7;
        double lon = (double)lon_i * 1e-7;

        uint16_t geo_alt_raw = read_le16(&msg[15]);
        uint16_t height_raw  = read_le16(&msg[17]);
        float alt_m = ((float)geo_alt_raw * 0.5f) - 1000.0f;
        float h_agl = ((float)height_raw * 0.5f) - 1000.0f;

        if (lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0 &&
            (fabs(lat) > 0.0001 || fabs(lon) > 0.0001)) {
            d->has_location = true;
            d->lat_deg = lat;
            d->lon_deg = lon;
            d->alt_m = alt_m;
            d->height_agl_m = h_agl;
            d->speed_mps = spd;
            d->heading_deg = dir;
        }
    } else if (msg_type == 0x4) {
        /* System Message (Operator Location) */
        int32_t op_lat_i = read_le32(&msg[2]);
        int32_t op_lon_i = read_le32(&msg[6]);
        double olat = (double)op_lat_i * 1e-7;
        double olon = (double)op_lon_i * 1e-7;
        if (olat >= -90.0 && olat <= 90.0 && olon >= -180.0 && olon <= 180.0 &&
            (fabs(olat) > 0.0001 || fabs(olon) > 0.0001)) {
            d->has_operator = true;
            d->op_lat_deg = olat;
            d->op_lon_deg = olon;
        }
    }
}

void drone_rid_feed_odid(const uint8_t mac[6], const uint8_t *payload, size_t len,
                         int8_t rssi_dbm, uint8_t transport, uint64_t now_ms)
{
    if (!mac || !payload || len < 25) return;

    lock_drones();
    drone_track_t *d = find_or_alloc_locked(mac, now_ms);
    d->rssi_dbm = rssi_dbm;
    d->transport = transport;
    d->last_seen_ms = now_ms;
    d->frame_count++;
    s_total_frames++;

    uint8_t msg_type = (payload[0] >> 4) & 0x0F;
    if (msg_type == 0xF && len >= 28) {
        /* ASTM F3411 Message Pack: byte0=0xF0|ver, byte1=msg_size(25), byte2=msg_count */
        uint8_t msg_sz = payload[1];
        uint8_t msg_cnt = payload[2];
        if (msg_sz == 25 && msg_cnt > 0 && msg_cnt <= 10) {
            for (uint8_t i = 0; i < msg_cnt; i++) {
                size_t off = 3U + (size_t)i * 25U;
                if (off + 25U <= len) {
                    parse_single_msg_locked(d, &payload[off]);
                }
            }
        }
    } else {
        parse_single_msg_locked(d, payload);
    }
    unlock_drones();
}

void drone_rid_step_sim(double base_lat, double base_lon, uint32_t tick, uint64_t now_ms)
{
    static const uint8_t sim_mac[6] = { 0x60, 0x60, 0x1F, 0xD1, 0x04, 0x2A };
    double angle = (double)(tick % 60) * (2.0 * M_PI / 60.0);
    double r_deg = 0.0022; /* ~240 m orbit radius */
    double dlat = base_lat + r_deg * cos(angle);
    double dlon = base_lon + r_deg * sin(angle);
    double heading = fmod((angle * 180.0 / M_PI) + 90.0, 360.0);

    /* Pack Basic ID + Location + Operator System into an ASTM F3411 Message Pack */
    uint8_t pack[3 + 25 * 3];
    memset(pack, 0, sizeof(pack));
    pack[0] = 0xF2;
    pack[1] = 25;
    pack[2] = 3;

    /* Msg 0: Basic ID */
    uint8_t *m0 = &pack[3];
    m0[0] = 0x02;
    m0[1] = 0x12; /* Serial Number + Multirotor */
    memcpy(&m0[2], "1581F5FJD239A001SIM", 19);

    /* Msg 1: Location */
    uint8_t *m1 = &pack[3 + 25];
    m1[0] = 0x12;
    m1[1] = (heading >= 180.0) ? 0x02 : 0x00;
    m1[2] = (uint8_t)((heading >= 180.0) ? (heading - 180.0) : heading);
    m1[3] = (uint8_t)(14.5 / 0.25); /* 14.5 m/s */
    int32_t lat_i = (int32_t)(dlat * 1e7);
    int32_t lon_i = (int32_t)(dlon * 1e7);
    memcpy(&m1[5], &lat_i, 4);
    memcpy(&m1[9], &lon_i, 4);
    uint16_t alt_raw = (uint16_t)((165.0 + 75.0 + 1000.0) / 0.5);
    uint16_t h_raw   = (uint16_t)((75.0 + 1000.0) / 0.5);
    memcpy(&m1[15], &alt_raw, 2);
    memcpy(&m1[17], &h_raw, 2);

    /* Msg 2: System (Operator) */
    uint8_t *m2 = &pack[3 + 50];
    m2[0] = 0x42;
    int32_t olat = (int32_t)((base_lat - 0.0005) * 1e7);
    int32_t olon = (int32_t)((base_lon + 0.0006) * 1e7);
    memcpy(&m2[2], &olat, 4);
    memcpy(&m2[6], &olon, 4);

    drone_rid_feed_odid(sim_mac, pack, sizeof(pack), -64, 3, now_ms);
}

static float calc_bearing_deg(double lat1, double lon1, double lat2, double lon2)
{
    double r1 = lat1 * M_PI / 180.0;
    double r2 = lat2 * M_PI / 180.0;
    double dl = (lon2 - lon1) * M_PI / 180.0;
    double y = sin(dl) * cos(r2);
    double x = cos(r1) * sin(r2) - sin(r1) * cos(r2) * cos(dl);
    double b = atan2(y, x) * 180.0 / M_PI;
    if (b < 0.0) b += 360.0;
    return (float)b;
}

void drone_rid_get_snapshot(drone_snapshot_t *out, bool own_fix, double own_lat,
                            double own_lon, uint64_t now_ms)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    lock_drones();
    out->total_frames = s_total_frames;
    for (int i = 0; i < DRONE_MAX_TRACKS; i++) {
        if (!s_tracks[i].valid) continue;
        if (now_ms > s_tracks[i].last_seen_ms &&
            (now_ms - s_tracks[i].last_seen_ms) > DRONE_STALE_MS) {
            s_tracks[i].valid = false;
            continue;
        }
        drone_track_t tr = s_tracks[i];
        if (own_fix && tr.has_location) {
            tr.dist_m = (float)fusion_haversine_m(own_lat, own_lon, tr.lat_deg, tr.lon_deg);
            tr.bearing_deg = calc_bearing_deg(own_lat, own_lon, tr.lat_deg, tr.lon_deg);
        } else {
            tr.dist_m = -1.0f;
            tr.bearing_deg = 0.0f;
        }
        out->tracks[out->count++] = tr;
    }
    unlock_drones();
}

const char *drone_ua_type_name(uint8_t ua_type)
{
    switch (ua_type) {
        case 1:  return "Aeroplane";
        case 2:  return "Multirotor";
        case 3:  return "Gyroplane";
        case 4:  return "VTOL";
        case 6:  return "Kite";
        case 7:  return "FreeBalloon";
        case 10: return "Glider";
        default: return "UAS";
    }
}
