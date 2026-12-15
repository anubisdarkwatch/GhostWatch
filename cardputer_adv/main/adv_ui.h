#pragma once

#include "adv_vault.h"
#include "gw_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_CTRL_COUNT 11

/** Render animated tactical boot splash screen (frame 0..total_frames-1). */
void adv_ui_splash(int frame, int total_frames);

/** Render crimson Konami-code TSCM Vault unlock glitch burst. */
void adv_ui_vault_unlock(int frame);

/** Render PIN Lock or PIN/Duress Setup screen. */
void adv_ui_pin_screen(const char *title, const char *subtitle,
                       int digits_entered, const char *err_msg, bool is_duress_setup);

/** Render active GhostWatch HUD page (0..6). */
void adv_ui_render(
    const gw_state_t *st,
    int page,
    int fox_cursor,
    int ctrl_cursor,
    const char *toast);

/** Render hidden TSCM Vault menu or sub-tool screen. */
void adv_ui_render_vault(
    const gw_state_t *st,
    const vault_state_t *vs,
    vault_tool_t tool,
    int cursor,
    const char *toast);

#ifdef __cplusplus
}
#endif
