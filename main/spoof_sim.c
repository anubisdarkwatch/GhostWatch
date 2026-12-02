#include "spoof_sim.h"
#include "drone_rid.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static ghostwatch_sim_mode_t s_mode = SIM_MODE_OFF;
static uint32_t s_tick = 0;

void spoof_sim_set_mode(ghostwatch_sim_mode_t mode)
{
    s_mode = mode;
    s_tick = 0;
}

ghostwatch_sim_mode_t spoof_sim_get_mode(void)
{
    return s_mode;
}

const char *spoof_sim_mode_name(ghostwatch_sim_mode_t mode)
{
    switch (mode) {
        case SIM_MODE_OFF:            return "off";
        case SIM_MODE_NORMAL_WALK:    return "walk";
        case SIM_MODE_TELEPORT_SPOOF: return "teleport";
        case SIM_MODE_MEACONING_SNR:  return "snr";
        case SIM_MODE_JAMMING_24G:    return "jam";
        case SIM_MODE_DRONE_DEMO:     return "drone";
        default:                      return "unknown";
    }
}

static void feed_nmea_body(gnss_state_t *gnss, const char *body, uint64_t now_ms)
{
    uint8_t csum = 0;
    for (const char *p = body; *p; p++) {
        csum ^= (uint8_t)(*p);
    }
    char line[128];
    snprintf(line, sizeof(line), "$%s*%02X\r\n", body, csum);
    gnss_parser_feed_line(gnss, line, now_ms);
}

static void deg_to_nmea(double deg, bool is_lon, char *out, size_t out_sz, char *hemi)
{
    if (deg < 0.0) {
        *hemi = is_lon ? 'W' : 'S';
        deg = -deg;
    } else {
        *hemi = is_lon ? 'E' : 'N';
    }
    int d = (int)deg;
    double m = (deg - (double)d) * 60.0;
    if (is_lon) {
        snprintf(out, out_sz, "%03d%07.4f", d, m);
    } else {
        snprintf(out, out_sz, "%02d%07.4f", d, m);
    }
}

void spoof_sim_step_1hz(gnss_state_t *gnss, uint64_t now_ms)
{
    if (s_mode == SIM_MODE_OFF || !gnss) return;

    s_tick++;

    /* Base coordinate: Austin, TX area */
    double lat = 30.267200;
    double lon = -97.743100;
    double alt = 165.0;
    double speed_knots = 2.5;
    double course = 45.0;
    uint32_t utc_sec = (18 * 3600 + s_tick) % 86400;
    int fix_qual = 1;
    double hdop = 0.9;

    if (s_mode == SIM_MODE_NORMAL_WALK || s_mode == SIM_MODE_DRONE_DEMO) {
        /* Smooth ~1.3 m/s walk northeast */
        lat += (double)s_tick * 0.000008;
        lon += (double)s_tick * 0.000008;
        speed_knots = 2.4;
        if (s_mode == SIM_MODE_DRONE_DEMO) {
            drone_rid_step_sim(lat, lon, s_tick, now_ms);
        }
    } else if (s_mode == SIM_MODE_TELEPORT_SPOOF) {
        /* 5 seconds of clean baseline, then sudden 1.6 km jump + sustained drift
         * while ambient Wi-Fi/802.15.4 anchors remain identical */
        if (s_tick > 5) {
            lat += 0.0145 + (double)(s_tick - 5) * 0.0003;
            lon -= 0.0060;
            alt = 340.0;
            speed_knots = 12.0;
            /* Also inject a 12-second UTC jump on the teleport tick */
            if (s_tick >= 6) {
                utc_sec = (utc_sec + 18) % 86400;
            }
        }
    } else if (s_mode == SIM_MODE_MEACONING_SNR) {
        /* Slow covert pull-off drift + textbook flat high-SNR single-constellation GPS spoof */
        if (s_tick > 4) {
            lat += (double)(s_tick - 4) * 0.00045;
            speed_knots = 4.0;
        }
    } else if (s_mode == SIM_MODE_JAMMING_24G) {
        /* C/N0 collapses; after tick 6, fix drops entirely */
        if (s_tick > 6) {
            fix_qual = 0;
            hdop = 25.0;
        } else {
            hdop = 4.8;
        }
    }

    uint32_t hh = utc_sec / 3600;
    uint32_t mm = (utc_sec % 3600) / 60;
    uint32_t ss = utc_sec % 60;

    char lat_s[16], lon_s[16];
    char lat_h = 'N', lon_h = 'W';
    deg_to_nmea(lat, false, lat_s, sizeof(lat_s), &lat_h);
    deg_to_nmea(lon, true, lon_s, sizeof(lon_s), &lon_h);

    char body[112];
    snprintf(body, sizeof(body),
             "GNRMC,%02lu%02lu%02lu.00,%c,%s,%c,%s,%c,%.1f,%.1f,241126,,,A",
             (unsigned long)hh, (unsigned long)mm, (unsigned long)ss,
             fix_qual ? 'A' : 'V', lat_s, lat_h, lon_s, lon_h, speed_knots, course);
    feed_nmea_body(gnss, body, now_ms);

    snprintf(body, sizeof(body),
             "GNGGA,%02lu%02lu%02lu.00,%s,%c,%s,%c,%d,%02d,%.1f,%.1f,M,-23.0,M,,",
             (unsigned long)hh, (unsigned long)mm, (unsigned long)ss,
             lat_s, lat_h, lon_s, lon_h, fix_qual, fix_qual ? 10 : 0, hdop, alt);
    feed_nmea_body(gnss, body, now_ms);

    snprintf(body, sizeof(body),
             "GNGSA,A,%d,03,07,12,19,24,31,66,71,78,84,,,%.1f,%.1f,%.1f",
             fix_qual ? 3 : 1, hdop * 1.4, hdop, hdop * 1.1);
    feed_nmea_body(gnss, body, now_ms);

    if (s_mode == SIM_MODE_MEACONING_SNR && s_tick > 3) {
        /* Single-antenna SDR spoofer: ALL GPS satellites snap to ~47 dB-Hz regardless of elevation,
         * and GLONASS disappears completely! */
        feed_nmea_body(gnss, "GPGSV,2,1,08,03,12,045,47,07,18,130,48,12,22,210,47,19,65,305,47", now_ms);
        feed_nmea_body(gnss, "GPGSV,2,2,08,24,74,015,48,31,81,180,47,05,15,270,47,14,62,095,48", now_ms);
    } else if (s_mode == SIM_MODE_JAMMING_24G && s_tick > 3) {
        /* Severe L1 C/N0 collapse */
        int snr = (s_tick > 6) ? 11 : 19;
        snprintf(body, sizeof(body),
                 "GPGSV,1,1,04,03,20,045,%d,12,68,210,%d,24,74,015,%d,31,15,180,%d",
                 snr, snr + 2, snr + 1, snr - 1);
        feed_nmea_body(gnss, body, now_ms);
    } else {
        /* Realistic sky: low-elevation SVs ~24-29 dB-Hz, high-elevation SVs ~40-46 dB-Hz,
         * healthy GPS + GLONASS mix */
        int jitter = (int)(s_tick % 3) - 1;
        snprintf(body, sizeof(body),
                 "GPGSV,2,1,06,03,14,045,%d,07,21,130,%d,12,48,210,%d,19,68,305,%d",
                 24 + jitter, 27 - jitter, 37 + jitter, 43 + jitter);
        feed_nmea_body(gnss, body, now_ms);
        snprintf(body, sizeof(body),
                 "GPGSV,2,2,06,24,76,015,%d,31,18,265,%d",
                 45 - jitter, 26 + jitter);
        feed_nmea_body(gnss, body, now_ms);
        snprintf(body, sizeof(body),
                 "GLGSV,1,1,04,66,19,090,%d,71,59,170,%d,78,72,295,%d,84,23,340,%d",
                 25 - jitter, 39 + jitter, 42 - jitter, 28 + jitter);
        feed_nmea_body(gnss, body, now_ms);
    }
}

int8_t spoof_sim_ed_noise_boost_db(void)
{
    if (s_mode == SIM_MODE_JAMMING_24G && s_tick > 3) {
        return 26; /* Simulate +26 dB broadband noise surge across 2.4 GHz */
    }
    return 0;
}
