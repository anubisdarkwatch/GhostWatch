#pragma once

#include <stdint.h>
#include "gnss_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIM_MODE_OFF            = 0, /* Live Rabbit-Labs GPS UART */
    SIM_MODE_NORMAL_WALK    = 1, /* Clean multi-constellation outdoor walk */
    SIM_MODE_TELEPORT_SPOOF = 2, /* Stationary RF anchors while GPS teleports 1.5 km */
    SIM_MODE_MEACONING_SNR  = 3, /* Classic HackRF/SDR spoofer: flat high SNR + GPS-only takeover */
    SIM_MODE_JAMMING_24G    = 4, /* GNSS C/N0 collapse + 2.4 GHz broadband ED noise surge */
    SIM_MODE_DRONE_DEMO     = 5, /* Clean GPS walk + orbiting ASTM F3411 Drone Remote ID */
} ghostwatch_sim_mode_t;

void spoof_sim_set_mode(ghostwatch_sim_mode_t mode);
ghostwatch_sim_mode_t spoof_sim_get_mode(void);
const char *spoof_sim_mode_name(ghostwatch_sim_mode_t mode);

/**
 * Generate one 1 Hz epoch of checksummed NMEA sentences for the active sim mode
 * and feed them directly into the GNSS parser.
 */
void spoof_sim_step_1hz(gnss_state_t *gnss, uint64_t now_ms);

/** Extra synthetic dB offset to inject into 2.4 GHz ED scan during SIM_MODE_JAMMING_24G. */
int8_t spoof_sim_ed_noise_boost_db(void);

#ifdef __cplusplus
}
#endif
