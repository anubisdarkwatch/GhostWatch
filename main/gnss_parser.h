#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GNSS_MAX_SATS 48

typedef enum {
    GNSS_CONST_UNKNOWN = 0,
    GNSS_CONST_GPS     = 1,
    GNSS_CONST_GLONASS = 2,
    GNSS_CONST_BEIDOU  = 3,
    GNSS_CONST_GALILEO = 4,
} gnss_constellation_t;

typedef struct {
    uint8_t  constellation; /* gnss_constellation_t */
    uint16_t prn;
    int8_t   elevation_deg; /* 0..90, -1 if unknown */
    uint16_t azimuth_deg;   /* 0..359 */
    int8_t   snr_dbhz;      /* 0..99, -1 if not tracking */
    bool     in_use;
    uint64_t last_seen_ms;
} gnss_sat_t;

typedef struct {
    bool     has_fix;
    uint8_t  fix_quality;   /* 0=none, 1=GPS, 2=DGPS, ... */
    uint8_t  fix_mode;      /* 1=no fix, 2=2D, 3=3D */
    double   lat_deg;
    double   lon_deg;
    float    alt_m;
    float    speed_mps;
    float    course_deg;
    float    hdop;
    float    pdop;
    float    vdop;

    /* UTC epoch seconds (seconds within day + date) */
    uint32_t utc_time_sec;  /* 0..86399 */
    uint32_t utc_date;      /* DDMMYY */
    bool     utc_valid;
    uint64_t last_fix_ms;   /* monotonic ms when last valid RMC/GGA arrived */
    uint64_t last_nmea_ms;  /* monotonic ms when any valid NMEA arrived */

    /* Satellite skyplot */
    gnss_sat_t sats[GNSS_MAX_SATS];
    uint8_t    sat_count;
    uint8_t    sats_used;

    /* Computed sky statistics */
    uint8_t tracked_with_snr;
    uint8_t gps_tracked;
    uint8_t glonass_tracked;
    uint8_t beidou_tracked;
    uint8_t galileo_tracked;

    float   snr_mean;
    float   snr_stddev;
    float   low_elev_snr_mean;
    float   high_elev_snr_mean;
    uint8_t low_elev_count;
    uint8_t high_elev_count;
    float   gps_snr_mean;
    float   non_gps_snr_mean;

    /* Diagnostic counters */
    uint32_t sentences_ok;
    uint32_t sentences_bad_csum;
} gnss_state_t;

/** Initialize GNSS parser state. */
void gnss_parser_init(gnss_state_t *st);

/** Verify NMEA checksum (*HH). Returns true if valid. */
bool gnss_verify_checksum(const char *sentence);

/** Feed a single NMEA line (with or without CR/LF). Returns true if parsed. */
bool gnss_parser_feed_line(gnss_state_t *st, const char *line, uint64_t now_ms);

/** Recompute sky statistics and expire stale satellites. */
void gnss_parser_update_stats(gnss_state_t *st, uint64_t now_ms);

/** Format a human-readable constellation tag ("GPS", "GLO", "BDS", "GAL"). */
const char *gnss_const_name(uint8_t constellation);

#ifdef __cplusplus
}
#endif
