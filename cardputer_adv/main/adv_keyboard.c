#include "adv_keyboard.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "adv_kb";

/* Verified M5Stack Cardputer-Adv internal I2C + TCA8418 pins */
#define PIN_I2C_SDA     8
#define PIN_I2C_SCL     9
#define PIN_TCA_INT     11
#define PIN_BTN_G0      0
#define TCA8418_ADDR    0x34

/* TCA8418 registers */
#define REG_CFG         0x01
#define REG_INT_STAT    0x02
#define REG_KEY_LCK_EC  0x03
#define REG_KEY_EVENT_A 0x04
#define REG_KP_GPIO1    0x1D
#define REG_KP_GPIO2    0x1E
#define REG_KP_GPIO3    0x1F

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_tca = NULL;
static bool s_tca_ok = false;
static bool s_fn_held = false;
static bool s_g0_prev = true;
static int64_t s_g0_last_ms = 0;

/* Official M5Cardputer 4x14 base keymap (src/utility/Keyboard/Keyboard.h) */
static const char s_keymap[4][14] = {
    {'`','1','2','3','4','5','6','7','8','9','0','-','=','\b'},
    {'\t','q','w','e','r','t','y','u','i','o','p','[',']','\\'},
    {0x01,0x02,'a','s','d','f','g','h','j','k','l',';','\'','\n'}, /* 0x01=FN, 0x02=SHIFT */
    {0x03,0x04,0x05,'z','x','c','v','b','n','m',',','.','/',' '}   /* 0x03=CTRL,0x04=OPT,0x05=ALT */
};

static esp_err_t tca_write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_tca, buf, sizeof(buf), 50);
}

static esp_err_t tca_read_reg(uint8_t reg, uint8_t *out)
{
    return i2c_master_transmit_receive(s_tca, &reg, 1, out, 1, 50);
}

i2c_master_bus_handle_t adv_i2c_get_bus(void)
{
    return s_bus;
}

esp_err_t adv_keyboard_init(void)
{
    /* G0 top button (active low) */
    gpio_config_t g0 = {
        .pin_bit_mask = (1ULL << PIN_BTN_G0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&g0);

    gpio_config_t irq = {
        .pin_bit_mask = (1ULL << PIN_TCA_INT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&irq);

    i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = PIN_I2C_SCL,
        .sda_io_num = PIN_I2C_SDA,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = TCA8418_ADDR,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_tca);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TCA8418 add failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Configure 7x8 keypad matrix (matching Adafruit_TCA8418::matrix(7, 8)) */
    if (tca_write_reg(REG_KP_GPIO1, 0x7F) == ESP_OK &&
        tca_write_reg(REG_KP_GPIO2, 0xFF) == ESP_OK &&
        tca_write_reg(REG_KP_GPIO3, 0x00) == ESP_OK &&
        tca_write_reg(REG_CFG, 0x11) == ESP_OK) {
        /* Drain any stale FIFO events */
        uint8_t ev = 0;
        for (int i = 0; i < 16; i++) {
            if (tca_read_reg(REG_KEY_EVENT_A, &ev) != ESP_OK || ev == 0) break;
        }
        tca_write_reg(REG_INT_STAT, 0x1F);
        s_tca_ok = true;
        ESP_LOGI(TAG, "TCA8418 I2C keyboard ready at 0x34 (SDA=8 SCL=9 INT=11)");
    } else {
        ESP_LOGW(TAG, "TCA8418 not responding at 0x34 (G0 button fallback active)");
    }

    return ESP_OK;
}

static adv_action_t map_char_to_action(char ch, bool fn)
{
    if (fn) {
        if (ch == ';') return ADV_ACT_UP;
        if (ch == '.') return ADV_ACT_DOWN;
        if (ch == ',') return ADV_ACT_PREV;
        if (ch == '/') return ADV_ACT_NEXT;
        if (ch == '`') return ADV_ACT_ESC;
    }

    switch (ch) {
        case '1': return ADV_ACT_TAB_0;
        case '2': return ADV_ACT_TAB_1;
        case '3': return ADV_ACT_TAB_2;
        case '4': return ADV_ACT_TAB_3;
        case '5': return ADV_ACT_TAB_4;
        case '6': return ADV_ACT_TAB_5;
        case '7': return ADV_ACT_TAB_6;
        case '\t': return ADV_ACT_NEXT;
        case '\n':
        case ' ': return ADV_ACT_ENTER;
        case '\b':
        case '`': return ADV_ACT_ESC;
        case ';':
        case 'k': return ADV_ACT_UP;
        case '.':
        case 'j': return ADV_ACT_DOWN;
        case ',':
        case 'h': return ADV_ACT_PREV;
        case '/':
        case 'l': return ADV_ACT_NEXT;
        case 's': return ADV_ACT_SIM;
        case 'z': return ADV_ACT_ZONE;
        case 'm': return ADV_ACT_MUTE;
        case 'r': return ADV_ACT_RECAL;
        case 'c': return ADV_ACT_CLEAR;
        case 'x': return ADV_ACT_STOP;
        case 'u': return ADV_ACT_UART_CYCLE;
        case 'b': return ADV_ACT_KEY_B;
        case 'a': return ADV_ACT_KEY_A;
        case 'v': return ADV_ACT_VIEW;
        case 'p': return ADV_ACT_PRIVACY;
        case 'w': return ADV_ACT_WATCH;
        case 'i': return ADV_ACT_IGNORE;
        default:  return ADV_ACT_NONE;
    }
}

adv_action_t adv_keyboard_poll(void)
{
    /* Physical G0 button cycles pages cleanly even without keyboard */
    bool g0 = (gpio_get_level(PIN_BTN_G0) != 0);
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (s_g0_prev && !g0 && (now_ms - s_g0_last_ms) > 220) {
        s_g0_last_ms = now_ms;
        s_g0_prev = g0;
        return ADV_ACT_NEXT;
    }
    s_g0_prev = g0;

    if (!s_tca_ok) return ADV_ACT_NONE;

    uint8_t cnt = 0;
    if (tca_read_reg(REG_KEY_LCK_EC, &cnt) != ESP_OK) return ADV_ACT_NONE;
    cnt &= 0x0F;
    if (cnt == 0) return ADV_ACT_NONE;

    while (cnt-- > 0) {
        uint8_t ev = 0;
        if (tca_read_reg(REG_KEY_EVENT_A, &ev) != ESP_OK || ev == 0) break;
        bool pressed = (ev & 0x80U) != 0;
        uint8_t code = (ev & 0x7FU);
        if (code == 0 || code > 80) continue;
        code--;

        uint8_t raw_r = code / 10;
        uint8_t raw_c = code % 10;

        /* Official M5Cardputer TCA8418 -> 4x14 remap */
        uint8_t col = (uint8_t)(raw_r * 2 + (raw_c > 3 ? 1 : 0));
        uint8_t row = (uint8_t)((raw_c + 4) % 4);
        if (row >= 4 || col >= 14) continue;

        char ch = s_keymap[row][col];
        if (ch == 0x01) { /* FN */
            s_fn_held = pressed;
            continue;
        }
        if (!pressed) continue;

        adv_action_t act = map_char_to_action(ch, s_fn_held);
        if (act != ADV_ACT_NONE) {
            tca_write_reg(REG_INT_STAT, 0x01);
            return act;
        }
    }

    tca_write_reg(REG_INT_STAT, 0x01);
    return ADV_ACT_NONE;
}

char adv_keyboard_poll_char(void)
{
    if (!s_tca_ok) return 0;
    uint8_t cnt = 0;
    if (tca_read_reg(REG_KEY_LCK_EC, &cnt) != ESP_OK) return 0;
    cnt &= 0x0F;
    while (cnt-- > 0) {
        uint8_t ev = 0;
        if (tca_read_reg(REG_KEY_EVENT_A, &ev) != ESP_OK || ev == 0) break;
        bool pressed = (ev & 0x80U) != 0;
        uint8_t code = (ev & 0x7FU);
        if (code == 0 || code > 80) continue;
        code--;
        uint8_t raw_r = code / 10;
        uint8_t raw_c = code % 10;
        uint8_t col = (uint8_t)(raw_r * 2 + (raw_c > 3 ? 1 : 0));
        uint8_t row = (uint8_t)((raw_c + 4) % 4);
        if (row >= 4 || col >= 14) continue;
        char ch = s_keymap[row][col];
        if (!pressed) continue;
        if ((ch >= '0' && ch <= '9') || ch == '\n' || ch == '\b' || ch == '`' || ch == ' ') {
            tca_write_reg(REG_INT_STAT, 0x01);
            return ch;
        }
    }
    tca_write_reg(REG_INT_STAT, 0x01);
    return 0;
}
