#include "gnss_parser.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SAT_STALE_MS 6500ULL

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

void gnss_parser_init(gnss_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->hdop = 99.9f;
    st->pdop = 99.9f;
    st->vdop = 99.9f;
}

bool gnss_verify_checksum(const char *sentence)
{
    if (!sentence || sentence[0] != '$') return false;
    uint8_t calc = 0;
    const char *p = sentence + 1;
    while (*p && *p != '*' && *p != '\r' && *p != '\n') {
        calc ^= (uint8_t)(*p);
        p++;
    }
    if (*p != '*') return false;
    int hi = hex_val(p[1]);
    int lo = hex_val(p[2]);
    if (hi < 0 || lo < 0) return false;
    return calc == (uint8_t)((hi << 4) | lo);
}

static gnss_constellation_t talker_to_const(const char *talker)
{
    if (talker[0] == 'G' && talker[1] == 'P') return GNSS_CONST_GPS;
    if (talker[0] == 'G' && talker[1] == 'L') return GNSS_CONST_GLONASS;
    if ((talker[0] == 'G' && talker[1] == 'B') || (talker[0] == 'B' && talker[1] == 'D')) {
        return GNSS_CONST_BEIDOU;
    }
    if (talker[0] == 'G' && talker[1] == 'A') return GNSS_CONST_GALILEO;
    return GNSS_CONST_UNKNOWN;
}

static double parse_nmea_coord(const char *field, const char *hemi)
{
    if (!field || !*field) return 0.0;
    double raw = strtod(field, NULL);
    int deg = (int)(raw / 100.0);
    double mins = raw - (deg * 100.0);
    double val = (double)deg + (mins / 60.0);
    if (hemi && (*hemi == 'S' || *hemi == 'W')) {
        val = -val;
    }
    return val;
}

static bool parse_utc_hhmmss(const char *field, uint32_t *out_sec)
{
    if (!field || strlen(field) < 6) return false;
    for (int i = 0; i < 6; i++) {
        if (!isdigit((unsigned char)field[i])) return false;
    }
    uint32_t hh = (uint32_t)((field[0] - '0') * 10 + (field[1] - '0'));
    uint32_t mm = (uint32_t)((field[2] - '0') * 10 + (field[3] - '0'));
    uint32_t ss = (uint32_t)((field[4] - '0') * 10 + (field[5] - '0'));
    if (hh > 23 || mm > 59 || ss > 60) return false;
    *out_sec = hh * 3600U + mm * 60U + ss;
    return true;
}

static int split_csv(char *buf, char *fields[], int max_fields)
{
    int count = 0;
    char *p = buf;
    while (count < max_fields) {
        fields[count++] = p;
        char *comma = strchr(p, ',');
        if (!comma) break;
        *comma = '\0';
        p = comma + 1;
    }
    return count;
}

static gnss_sat_t *find_or_add_sat(gnss_state_t *st, uint8_t constellation, uint16_t prn)
{
    for (uint8_t i = 0; i < st->sat_count; i++) {
        if (st->sats[i].constellation == constellation && st->sats[i].prn == prn) {
            return &st->sats[i];
        }
    }
    if (st->sat_count < GNSS_MAX_SATS) {
        gnss_sat_t *s = &st->sats[st->sat_count++];
        memset(s, 0, sizeof(*s));
        s->constellation = constellation;
        s->prn = prn;
        s->elevation_deg = -1;
        s->snr_dbhz = -1;
        return s;
    }
    /* Replace oldest entry if full */
    uint8_t oldest_idx = 0;
    uint64_t oldest_ts = st->sats[0].last_seen_ms;
    for (uint8_t i = 1; i < st->sat_count; i++) {
        if (st->sats[i].last_seen_ms < oldest_ts) {
            oldest_ts = st->sats[i].last_seen_ms;
            oldest_idx = i;
        }
    }
    gnss_sat_t *s = &st->sats[oldest_idx];
    memset(s, 0, sizeof(*s));
    s->constellation = constellation;
    s->prn = prn;
    s->elevation_deg = -1;
    s->snr_dbhz = -1;
    return s;
}

bool gnss_parser_feed_line(gnss_state_t *st, const char *line, uint64_t now_ms)
{
    if (!st || !line) return false;

    /* Skip leading whitespace */
    while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n') {
        line++;
    }
    if (*line != '$') return false;

    if (!gnss_verify_checksum(line)) {
        st->sentences_bad_csum++;
        return false;
    }

    char copy[128];
    size_t n = 0;
    const char *src = line + 1;
    while (*src && *src != '*' && *src != '\r' && *src != '\n' && n < sizeof(copy) - 1) {
        copy[n++] = *src++;
    }
    copy[n] = '\0';

    char *fields[24];
    int nf = split_csv(copy, fields, 24);
    if (nf < 2 || strlen(fields[0]) < 5) return false;

    const char *talker = fields[0];
    const char *type = fields[0] + 2;

    st->sentences_ok++;
    st->last_nmea_ms = now_ms;

    if (strcmp(type, "RMC") == 0 && nf >= 10) {
        uint32_t sec = 0;
        if (parse_utc_hhmmss(fields[1], &sec)) {
            st->utc_time_sec = sec;
            st->utc_valid = true;
        }
        bool active = (fields[2][0] == 'A');
        st->has_fix = active;
        if (active && fields[3][0] && fields[5][0]) {
            st->lat_deg = parse_nmea_coord(fields[3], fields[4]);
            st->lon_deg = parse_nmea_coord(fields[5], fields[6]);
            if (fields[7][0]) {
                st->speed_mps = (float)(strtod(fields[7], NULL) * 0.51444444);
            }
            if (fields[8][0]) {
                st->course_deg = (float)strtod(fields[8], NULL);
            }
            if (fields[9][0]) {
                st->utc_date = (uint32_t)strtoul(fields[9], NULL, 10);
            }
            st->last_fix_ms = now_ms;
        }
        return true;
    }

    if (strcmp(type, "GGA") == 0 && nf >= 10) {
        uint32_t sec = 0;
        if (parse_utc_hhmmss(fields[1], &sec)) {
            st->utc_time_sec = sec;
            st->utc_valid = true;
        }
        int qual = fields[6][0] ? atoi(fields[6]) : 0;
        st->fix_quality = (uint8_t)qual;
        st->sats_used = (uint8_t)(fields[7][0] ? atoi(fields[7]) : 0);
        if (fields[8][0]) {
            st->hdop = (float)strtod(fields[8], NULL);
        }
        if (fields[9][0]) {
            st->alt_m = (float)strtod(fields[9], NULL);
        }
        if (qual > 0 && fields[2][0] && fields[4][0]) {
            st->has_fix = true;
            st->lat_deg = parse_nmea_coord(fields[2], fields[3]);
            st->lon_deg = parse_nmea_coord(fields[4], fields[5]);
            st->last_fix_ms = now_ms;
        } else if (qual == 0) {
            st->has_fix = false;
        }
        return true;
    }

    if (strcmp(type, "GSA") == 0 && nf >= 18) {
        st->fix_mode = (uint8_t)(fields[2][0] ? atoi(fields[2]) : 1);
        if (fields[15][0]) st->pdop = (float)strtod(fields[15], NULL);
        if (fields[16][0]) st->hdop = (float)strtod(fields[16], NULL);
        if (fields[17][0]) st->vdop = (float)strtod(fields[17], NULL);
        /* Mark active PRNs */
        for (int f = 3; f <= 14; f++) {
            if (!fields[f][0]) continue;
            uint16_t prn = (uint16_t)atoi(fields[f]);
            for (uint8_t i = 0; i < st->sat_count; i++) {
                if (st->sats[i].prn == prn) {
                    st->sats[i].in_use = true;
                }
            }
        }
        return true;
    }

    if (strcmp(type, "GSV") == 0 && nf >= 4) {
        gnss_constellation_t c = talker_to_const(talker);
        /* Each GSV sentence carries up to 4 satellites starting at field 4 */
        for (int base = 4; base + 3 < nf; base += 4) {
            if (!fields[base][0]) continue;
            uint16_t prn = (uint16_t)atoi(fields[base]);
            if (prn == 0) continue;

            uint8_t resolved_const = (uint8_t)c;
            if (resolved_const == GNSS_CONST_UNKNOWN) {
                /* Infer from standard NMEA PRN ranges if talker was GN */
                if (prn <= 32) resolved_const = GNSS_CONST_GPS;
                else if (prn >= 65 && prn <= 96) resolved_const = GNSS_CONST_GLONASS;
                else resolved_const = GNSS_CONST_BEIDOU;
            }

            gnss_sat_t *sat = find_or_add_sat(st, resolved_const, prn);
            sat->elevation_deg = fields[base + 1][0] ? (int8_t)atoi(fields[base + 1]) : -1;
            sat->azimuth_deg   = fields[base + 2][0] ? (uint16_t)atoi(fields[base + 2]) : 0;
            sat->snr_dbhz      = fields[base + 3][0] ? (int8_t)atoi(fields[base + 3]) : -1;
            sat->last_seen_ms  = now_ms;
        }
        return true;
    }

    return false;
}

void gnss_parser_update_stats(gnss_state_t *st, uint64_t now_ms)
{
    if (!st) return;

    /* Prune stale satellites */
    uint8_t write_idx = 0;
    for (uint8_t i = 0; i < st->sat_count; i++) {
        if (now_ms >= st->sats[i].last_seen_ms &&
            (now_ms - st->sats[i].last_seen_ms) <= SAT_STALE_MS) {
            if (write_idx != i) {
                st->sats[write_idx] = st->sats[i];
            }
            write_idx++;
        }
    }
    st->sat_count = write_idx;

    /* Expire stale fix */
    if (st->has_fix && now_ms > st->last_fix_ms && (now_ms - st->last_fix_ms) > 5000ULL) {
        st->has_fix = false;
    }

    st->tracked_with_snr = 0;
    st->gps_tracked = 0;
    st->glonass_tracked = 0;
    st->beidou_tracked = 0;
    st->galileo_tracked = 0;
    st->low_elev_count = 0;
    st->high_elev_count = 0;

    double snr_sum = 0.0;
    double low_sum = 0.0;
    double high_sum = 0.0;
    double gps_sum = 0.0;
    double non_gps_sum = 0.0;
    uint8_t non_gps_cnt = 0;

    for (uint8_t i = 0; i < st->sat_count; i++) {
        const gnss_sat_t *s = &st->sats[i];
        if (s->snr_dbhz <= 0) continue;

        st->tracked_with_snr++;
        snr_sum += (double)s->snr_dbhz;

        switch (s->constellation) {
            case GNSS_CONST_GPS:
                st->gps_tracked++;
                gps_sum += (double)s->snr_dbhz;
                break;
            case GNSS_CONST_GLONASS:
                st->glonass_tracked++;
                non_gps_sum += (double)s->snr_dbhz;
                non_gps_cnt++;
                break;
            case GNSS_CONST_BEIDOU:
                st->beidou_tracked++;
                non_gps_sum += (double)s->snr_dbhz;
                non_gps_cnt++;
                break;
            case GNSS_CONST_GALILEO:
                st->galileo_tracked++;
                non_gps_sum += (double)s->snr_dbhz;
                non_gps_cnt++;
                break;
            default:
                break;
        }

        if (s->elevation_deg >= 0 && s->elevation_deg <= 25) {
            st->low_elev_count++;
            low_sum += (double)s->snr_dbhz;
        } else if (s->elevation_deg >= 55) {
            st->high_elev_count++;
            high_sum += (double)s->snr_dbhz;
        }
    }

    if (st->tracked_with_snr > 0) {
        double mean = snr_sum / (double)st->tracked_with_snr;
        double var = 0.0;
        for (uint8_t i = 0; i < st->sat_count; i++) {
            if (st->sats[i].snr_dbhz <= 0) continue;
            double d = (double)st->sats[i].snr_dbhz - mean;
            var += d * d;
        }
        st->snr_mean = (float)mean;
        st->snr_stddev = (float)sqrt(var / (double)st->tracked_with_snr);
    } else {
        st->snr_mean = 0.0f;
        st->snr_stddev = 0.0f;
    }

    st->low_elev_snr_mean  = st->low_elev_count  ? (float)(low_sum / st->low_elev_count)   : 0.0f;
    st->high_elev_snr_mean = st->high_elev_count ? (float)(high_sum / st->high_elev_count) : 0.0f;
    st->gps_snr_mean       = st->gps_tracked     ? (float)(gps_sum / st->gps_tracked)      : 0.0f;
    st->non_gps_snr_mean   = non_gps_cnt         ? (float)(non_gps_sum / non_gps_cnt)      : 0.0f;
}

const char *gnss_const_name(uint8_t constellation)
{
    switch (constellation) {
        case GNSS_CONST_GPS:     return "GPS";
        case GNSS_CONST_GLONASS: return "GLO";
        case GNSS_CONST_BEIDOU:  return "BDS";
        case GNSS_CONST_GALILEO: return "GAL";
        default:                 return "UNK";
    }
}
