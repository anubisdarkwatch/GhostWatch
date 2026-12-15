#include "adv_display.h"

#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"

static const char *TAG = "adv_lcd";

/* Verified M5Stack Cardputer-Adv factory ST7789V2 pins (M5GFX esp32s3_board_data.hpp) */
#define PIN_LCD_SCLK 36
#define PIN_LCD_MOSI 35
#define PIN_LCD_DC   34
#define PIN_LCD_CS   37
#define PIN_LCD_RST  33
#define PIN_LCD_BL   38

static esp_lcd_panel_handle_t s_panel = NULL;
static uint16_t *s_fb = NULL;

/* Classic compact 5x7 ASCII bitmap font (0x20..0x7E) */
static const uint8_t s_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}, /* 'Z' */
    {0x00,0x7F,0x41,0x41,0x00}, /* '[' */
    {0x02,0x04,0x08,0x10,0x20}, /* '\' */
    {0x00,0x41,0x41,0x7F,0x00}, /* ']' */
    {0x04,0x02,0x01,0x02,0x04}, /* '^' */
    {0x40,0x40,0x40,0x40,0x40}, /* '_' */
    {0x00,0x01,0x02,0x04,0x00}, /* '`' */
    {0x20,0x54,0x54,0x54,0x78}, /* 'a' */
    {0x7F,0x48,0x44,0x44,0x38}, /* 'b' */
    {0x38,0x44,0x44,0x44,0x20}, /* 'c' */
    {0x38,0x44,0x44,0x48,0x7F}, /* 'd' */
    {0x38,0x54,0x54,0x54,0x18}, /* 'e' */
    {0x08,0x7E,0x09,0x01,0x02}, /* 'f' */
    {0x0C,0x52,0x52,0x52,0x3E}, /* 'g' */
    {0x7F,0x08,0x04,0x04,0x78}, /* 'h' */
    {0x00,0x44,0x7D,0x40,0x00}, /* 'i' */
    {0x20,0x40,0x44,0x3D,0x00}, /* 'j' */
    {0x7F,0x10,0x28,0x44,0x00}, /* 'k' */
    {0x00,0x41,0x7F,0x40,0x00}, /* 'l' */
    {0x7C,0x04,0x18,0x04,0x78}, /* 'm' */
    {0x7C,0x08,0x04,0x04,0x78}, /* 'n' */
    {0x38,0x44,0x44,0x44,0x38}, /* 'o' */
    {0x7C,0x14,0x14,0x14,0x08}, /* 'p' */
    {0x08,0x14,0x14,0x18,0x7C}, /* 'q' */
    {0x7C,0x08,0x04,0x04,0x08}, /* 'r' */
    {0x48,0x54,0x54,0x54,0x20}, /* 's' */
    {0x04,0x3F,0x44,0x40,0x20}, /* 't' */
    {0x3C,0x40,0x40,0x20,0x7C}, /* 'u' */
    {0x1C,0x20,0x40,0x20,0x1C}, /* 'v' */
    {0x3C,0x40,0x30,0x40,0x3C}, /* 'w' */
    {0x44,0x28,0x10,0x28,0x44}, /* 'x' */
    {0x0C,0x50,0x50,0x50,0x3C}, /* 'y' */
    {0x44,0x64,0x54,0x4C,0x44}, /* 'z' */
    {0x00,0x08,0x36,0x41,0x00}, /* '{' */
    {0x00,0x00,0x7F,0x00,0x00}, /* '|' */
    {0x00,0x41,0x36,0x08,0x00}, /* '}' */
    {0x08,0x04,0x08,0x10,0x08}, /* '~' */
};

esp_err_t adv_display_init(void)
{
    s_fb = (uint16_t *)heap_caps_malloc(ADV_LCD_W * ADV_LCD_H * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_fb) {
        s_fb = (uint16_t *)malloc(ADV_LCD_W * ADV_LCD_H * sizeof(uint16_t));
    }
    if (!s_fb) return ESP_ERR_NO_MEM;

    gpio_config_t bl_cfg = {
        .pin_bit_mask = (1ULL << PIN_LCD_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&bl_cfg);
    gpio_set_level(PIN_LCD_BL, 0);

    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_LCD_SCLK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ADV_LCD_W * ADV_LCD_H * 2 + 64,
    };
    esp_err_t err = spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) return err;

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = 40 * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 4,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &io_cfg, &io_handle);
    if (err != ESP_OK) return err;

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(io_handle, &panel_cfg, &s_panel);
    if (err != ESP_OK) return err;

    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    /* Landscape 240x135 (M5GFX rotation_offset=1, native offset_x=52, offset_y=40) */
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, true, false);
    esp_lcd_panel_set_gap(s_panel, 40, 53);
    esp_lcd_panel_disp_on_off(s_panel, true);

    adv_display_clear(adv_rgb(8, 13, 22));
    adv_display_flush();
    gpio_set_level(PIN_LCD_BL, 1);

    ESP_LOGI(TAG, "ST7789V2 240x135 initialized on SPI3 (SCLK=36 MOSI=35 DC=34 CS=37 RST=33 BL=38)");
    return ESP_OK;
}

void adv_display_set_backlight(bool on)
{
    gpio_set_level(PIN_LCD_BL, on ? 1 : 0);
}

void adv_display_clear(uint16_t color)
{
    if (!s_fb) return;
    for (int i = 0; i < ADV_LCD_W * ADV_LCD_H; i++) {
        s_fb[i] = color;
    }
}

void adv_display_pixel(int x, int y, uint16_t color)
{
    if (!s_fb || x < 0 || x >= ADV_LCD_W || y < 0 || y >= ADV_LCD_H) return;
    s_fb[y * ADV_LCD_W + x] = color;
}

void adv_display_hline(int x, int y, int w, uint16_t color)
{
    if (!s_fb || y < 0 || y >= ADV_LCD_H || w <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int x1 = x + w;
    if (x1 > ADV_LCD_W) x1 = ADV_LCD_W;
    uint16_t *row = &s_fb[y * ADV_LCD_W];
    for (int i = x0; i < x1; i++) row[i] = color;
}

void adv_display_vline(int x, int y, int h, uint16_t color)
{
    if (!s_fb || x < 0 || x >= ADV_LCD_W || h <= 0) return;
    int y0 = y < 0 ? 0 : y;
    int y1 = y + h;
    if (y1 > ADV_LCD_H) y1 = ADV_LCD_H;
    for (int j = y0; j < y1; j++) s_fb[j * ADV_LCD_W + x] = color;
}

void adv_display_line(int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (1) {
        adv_display_pixel(x0, y0, color);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void adv_display_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    for (int j = 0; j < h; j++) adv_display_hline(x, y + j, w, color);
}

void adv_display_rect(int x, int y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0) return;
    adv_display_hline(x, y, w, color);
    adv_display_hline(x, y + h - 1, w, color);
    adv_display_vline(x, y, h, color);
    adv_display_vline(x + w - 1, y, h, color);
}

void adv_display_fill_rrect(int x, int y, int w, int h, uint16_t color)
{
    if (w < 3 || h < 3) { adv_display_fill_rect(x, y, w, h, color); return; }
    adv_display_hline(x + 1, y, w - 2, color);
    adv_display_fill_rect(x, y + 1, w, h - 2, color);
    adv_display_hline(x + 1, y + h - 1, w - 2, color);
}

void adv_display_rrect(int x, int y, int w, int h, uint16_t color)
{
    if (w < 3 || h < 3) { adv_display_rect(x, y, w, h, color); return; }
    adv_display_hline(x + 1, y, w - 2, color);
    adv_display_hline(x + 1, y + h - 1, w - 2, color);
    adv_display_vline(x, y + 1, h - 2, color);
    adv_display_vline(x + w - 1, y + 1, h - 2, color);
}

void adv_display_circle(int cx, int cy, int r, uint16_t color)
{
    int x = r, y = 0, err = 1 - x;
    while (x >= y) {
        adv_display_pixel(cx + x, cy + y, color);
        adv_display_pixel(cx + y, cy + x, color);
        adv_display_pixel(cx - y, cy + x, color);
        adv_display_pixel(cx - x, cy + y, color);
        adv_display_pixel(cx - x, cy - y, color);
        adv_display_pixel(cx - y, cy - x, color);
        adv_display_pixel(cx + y, cy - x, color);
        adv_display_pixel(cx + x, cy - y, color);
        y++;
        if (err < 0) err += 2 * y + 1;
        else { x--; err += 2 * (y - x + 1); }
    }
}

void adv_display_fill_circle(int cx, int cy, int r, uint16_t color)
{
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r) {
                adv_display_pixel(cx + dx, cy + dy, color);
            }
        }
    }
}

int adv_display_text_w(const char *s, int scale)
{
    if (!s) return 0;
    int len = (int)strlen(s);
    if (len <= 0) return 0;
    return len * 6 * scale - scale;
}

void adv_display_text(int x, int y, const char *s, uint16_t fg, int scale)
{
    if (!s || scale <= 0) return;
    int cx = x;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c < 32 || c > 126) c = '?';
        const uint8_t *col = s_font5x7[c - 32];
        for (int i = 0; i < 5; i++) {
            uint8_t bits = col[i];
            for (int j = 0; j < 7; j++) {
                if (bits & (1U << j)) {
                    if (scale == 1) {
                        adv_display_pixel(cx + i, y + j, fg);
                    } else {
                        adv_display_fill_rect(cx + i * scale, y + j * scale, scale, scale, fg);
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

void adv_display_text_bold(int x, int y, const char *s, uint16_t fg, int scale)
{
    if (!s || scale <= 0) return;
    /* Bold crisp double-strike with +1px advance for high legibility on 1.14" IPS */
    int cx = x;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c < 32 || c > 126) c = '?';
        const uint8_t *col = s_font5x7[c - 32];
        for (int i = 0; i < 5; i++) {
            uint8_t bits = col[i];
            for (int j = 0; j < 7; j++) {
                if (bits & (1U << j)) {
                    if (scale == 1) {
                        adv_display_pixel(cx + i, y + j, fg);
                        adv_display_pixel(cx + i + 1, y + j, fg);
                    } else {
                        adv_display_fill_rect(cx + i * scale, y + j * scale, scale + 1, scale, fg);
                    }
                }
            }
        }
        cx += (6 * scale) + (scale == 1 ? 1 : 0);
    }
}

int adv_display_pill(int x, int y, const char *s, uint16_t fg, uint16_t bg, int pad_x, int h)
{
    int tw = adv_display_text_w(s, 1);
    int w = tw + pad_x * 2;
    adv_display_fill_rrect(x, y, w, h, bg);
    int ty = y + (h - 7) / 2;
    adv_display_text(x + pad_x, ty, s, fg, 1);
    return w;
}

int adv_display_pill_bold(int x, int y, const char *s, uint16_t fg, uint16_t bg, int pad_x, int h)
{
    int len = s ? (int)strlen(s) : 0;
    int tw = len > 0 ? (len * 7 - 1) : 0;
    int w = tw + pad_x * 2;
    adv_display_fill_rrect(x, y, w, h, bg);
    int ty = y + (h - 7) / 2;
    adv_display_text_bold(x + pad_x, ty, s, fg, 1);
    return w;
}

void adv_display_flush(void)
{
    if (s_panel && s_fb) {
        esp_lcd_panel_draw_bitmap(s_panel, 0, 0, ADV_LCD_W, ADV_LCD_H, s_fb);
    }
}
