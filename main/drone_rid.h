#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRONE_MAX_TRACKS 8
#define DRONE_STALE_MS   45000ULL

typedef struct {
    bool     valid;
    uint8_t  mac[6];
    char     uas_id[21];       /* ASTM F3411 Basic ID (20 chars + NUL) */
    uint8_t  ua_type;          /* 2=Helicopter/Multirotor, 1=Aeroplane, ... */
    uint8_t  transport;        /* 1=BLE, 2=Wi-Fi Beacon, 3=Sim */
    int8_t   rssi_dbm;

    bool     has_location;
    double   lat_deg;
    double   lon_deg;
    float    alt_m;
    float    height_agl_m;
    float    speed_mps;
    float    heading_deg;

    bool     has_operator;
    double   op_lat_deg;
    double   op_lon_deg;

    /* Computed relative to GhostWatch's GNSS position */
    float    dist_m;
    float    bearing_deg;

    uint32_t frame_count;
    uint64_t last_seen_ms;
} drone_track_t;

typedef struct {
    drone_track_t tracks[DRONE_MAX_TRACKS];
    uint8_t       count;
    uint32_t      total_frames;
} drone_snapshot_t;

void drone_rid_init(void);

/**
 * Feed a raw ASTM F3411 / OpenDroneID payload (25-byte single message or Message Pack).
 * transport: 1=BLE, 2=Wi-Fi, 3=Sim
 */
void drone_rid_feed_odid(const uint8_t mac[6], const uint8_t *payload, size_t len,
                         int8_t rssi_dbm, uint8_t transport, uint64_t now_ms);

/** Inject a realistic synthetic orbiting drone for indoor testing (`sim drone`). */
void drone_rid_step_sim(double base_lat, double base_lon, uint32_t tick, uint64_t now_ms);

/** Thread-safe snapshot, computing relative distance & bearing from own GNSS fix. */
void drone_rid_get_snapshot(drone_snapshot_t *out, bool own_fix, double own_lat,
                            double own_lon, uint64_t now_ms);

const char *drone_ua_type_name(uint8_t ua_type);

#ifdef __cplusplus
}
#endif
