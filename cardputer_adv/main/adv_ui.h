#pragma once

#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_CTRL_COUNT 8

/** Render animated tactical boot splash screen (frame 0..24). */
void adv_ui_splash(int frame, int total_frames);

/** Render active GhostWatch HUD page (0..6). */
void adv_ui_render(
    const gw_state_t *st,
    int page,
    int fox_cursor,
    int ctrl_cursor,
    const char *toast);

#ifdef __cplusplus
}
#endif
