#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ADV_LCD_W 240
#define ADV_LCD_H 135

/* RGB888 -> byte-swapped RGB565 for ST7789 SPI */
static inline uint16_t adv_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t c = (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
    return (uint16_t)((c >> 8) | (c << 8));
}

esp_err_t adv_display_init(void);
void adv_display_set_backlight(bool on);
void adv_display_clear(uint16_t color);
void adv_display_pixel(int x, int y, uint16_t color);
void adv_display_hline(int x, int y, int w, uint16_t color);
void adv_display_vline(int x, int y, int h, uint16_t color);
void adv_display_line(int x0, int y0, int x1, int y1, uint16_t color);
void adv_display_fill_rect(int x, int y, int w, int h, uint16_t color);
void adv_display_rect(int x, int y, int w, int h, uint16_t color);
void adv_display_fill_rrect(int x, int y, int w, int h, uint16_t color);
void adv_display_rrect(int x, int y, int w, int h, uint16_t color);
void adv_display_circle(int cx, int cy, int r, uint16_t color);
void adv_display_fill_circle(int cx, int cy, int r, uint16_t color);
void adv_display_text(int x, int y, const char *s, uint16_t fg, int scale);
void adv_display_text_bold(int x, int y, const char *s, uint16_t fg, int scale);
int  adv_display_text_w(const char *s, int scale);
int  adv_display_pill(int x, int y, const char *s, uint16_t fg, uint16_t bg, int pad_x, int h);
int  adv_display_pill_bold(int x, int y, const char *s, uint16_t fg, uint16_t bg, int pad_x, int h);
void adv_display_flush(void);

#ifdef __cplusplus
}
#endif
