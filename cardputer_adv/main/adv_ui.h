#pragma once

#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_CTRL_COUNT 8

void adv_ui_render(
    const gw_state_t *st,
    int page,
    int fox_cursor,
    int ctrl_cursor,
    const char *toast);

#ifdef __cplusplus
}
#endif
