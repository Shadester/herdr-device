// Waveshare ESP32-S3-Touch-LCD-3.5-C bring-up. See CLAUDE.md for sources and gotchas.
#include <assert.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_io_expander_tca9554.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7796.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_lcd_touch.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "board.h"

#define LCD_SPI_HOST SPI2_HOST
#define LCD_PIXEL_CLOCK_HZ (40 * 1000 * 1000)  // ponytail: 40MHz, drop to 20MHz if artifacts
#define LVGL_BUF_LINES 24
#define BL_MAX_DUTY 1023  // 10-bit LEDC

static void backlight_init(void)
{
    ledc_timer_config_t t = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&t));
    ledc_channel_config_t c = {
        .gpio_num = LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = BL_MAX_DUTY,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&c));
}

static int bl_duty = BL_MAX_DUTY;
static bool bl_on = true;

static void bl_apply(void)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, bl_on ? bl_duty : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void board_backlight(bool on)
{
    bl_on = on;
    bl_apply();
}

// Brightness 1..100 %, applied now if the backlight is on.
void board_brightness(int pct)
{
    bl_duty = BL_MAX_DUTY * pct / 100;
    bl_apply();
}

// Expander pin 1 resets LCD and touch. First I2C transaction can fail, so retry.
static void lcd_reset(i2c_master_bus_handle_t bus)
{
    esp_io_expander_handle_t io = NULL;
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 3 && err != ESP_OK; i++) {
        err = esp_io_expander_new_i2c_tca9554(bus, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &io);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_ERROR_CHECK(err);
    // Pin 7 is driven high by Waveshare's factory firmware too: it enables the speaker amplifier.
    ESP_ERROR_CHECK(esp_io_expander_set_dir(io, IO_EXPANDER_PIN_NUM_1 | IO_EXPANDER_PIN_NUM_7, IO_EXPANDER_OUTPUT));
    esp_io_expander_set_level(io, IO_EXPANDER_PIN_NUM_7, 1);
    esp_io_expander_set_level(io, IO_EXPANDER_PIN_NUM_1, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    esp_io_expander_set_level(io, IO_EXPANDER_PIN_NUM_1, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    esp_io_expander_set_level(io, IO_EXPANDER_PIN_NUM_1, 1);
    vTaskDelay(pdMS_TO_TICKS(200));
}

#define AXP2101_ADDR 0x34
static i2c_master_bus_handle_t bus;  // kept for the power rails

// AXP2101 registers (datasheet): 0x90 LDO on/off (bit4 BLDO1, bit5 BLDO2), 0x96/0x97 BLDO1/2
// voltage (0.5 V + 0.1 V * n), 0x15 VBUS voltage limit, 0x16 VBUS current limit.
static esp_err_t axp_update(i2c_master_dev_handle_t d, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t v;
    esp_err_t e = i2c_master_transmit_receive(d, &reg, 1, &v, 1, 100);
    if (e != ESP_OK) return e;
    uint8_t out[2] = {reg, (uint8_t)((v & ~mask) | (val & mask))};
    return i2c_master_transmit(d, out, 2, 100);
}

int board_power_camera(bool on)
{
    i2c_master_dev_handle_t d;
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP2101_ADDR, .scl_speed_hz = 100000};
    esp_err_t e = i2c_master_bus_add_device(bus, &cfg, &d);
    if (e != ESP_OK) return e;
    if (on) {
        e = axp_update(d, 0x15, 0x0f, 6);                    // VBUS min 4.36 V
        if (e == ESP_OK) e = axp_update(d, 0x16, 0x07, 4);   // 1500 mA
        if (e == ESP_OK) e = axp_update(d, 0x96, 0x1f, 10);  // BLDO1 1.5 V
        if (e == ESP_OK) e = axp_update(d, 0x97, 0x1f, 23);  // BLDO2 2.8 V
        if (e == ESP_OK) e = axp_update(d, 0x90, 0x30, 0x30);
    } else {
        e = axp_update(d, 0x90, 0x30, 0);
    }
    i2c_master_bus_rm_device(d);
    return e;
}

// Waveshare's examples switch ALDO1-4 on at 3.3 V (audio codec / amplifier rails, and more). Returns the
// on/off register before the change, or -1 on I2C failure.
int board_power_audio(void)
{
    i2c_master_dev_handle_t d;
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP2101_ADDR, .scl_speed_hz = 100000};
    if (i2c_master_bus_add_device(bus, &cfg, &d) != ESP_OK) return -1;
    uint8_t reg = 0x90, before = 0xff;
    i2c_master_transmit_receive(d, &reg, 1, &before, 1, 100);
    esp_err_t e = ESP_OK;
    for (uint8_t r = 0x92; r <= 0x95 && e == ESP_OK; r++) e = axp_update(d, r, 0x1f, 28);  // ALDO1-4: 3.3 V
    if (e == ESP_OK) e = axp_update(d, 0x90, 0x0f, 0x0f);
    i2c_master_bus_rm_device(d);
    return e == ESP_OK ? before : -1;
}

// ---------- IMU (QMI8658) and rotation ----------

static i2c_master_dev_handle_t imu;  // NULL when the chip does not answer: no auto-rotate, nothing else changes
static esp_lcd_touch_handle_t touch_h;

// QMI8658 registers (datasheet): 0x00 WHO_AM_I (0x05), 0x02 CTRL1 (bit6 address auto-increment), 0x03 CTRL2
// accel full scale and rate, 0x08 CTRL7 (bit0 accel on), 0x35.. accel X/Y/Z, 16 bit little endian.
static esp_err_t imu_write(uint8_t reg, uint8_t v)
{
    uint8_t out[2] = {reg, v};
    return i2c_master_transmit(imu, out, 2, 100);
}

bool board_imu_init(void)
{
    static const uint8_t addrs[] = {0x6B, 0x6A};  // SA0 high or low
    for (int i = 0; i < 2 && !imu; i++) {
        i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addrs[i], .scl_speed_hz = 100000};
        i2c_master_dev_handle_t d;
        if (i2c_master_bus_add_device(bus, &cfg, &d) != ESP_OK) continue;
        uint8_t reg = 0x00, id = 0;
        if (i2c_master_transmit_receive(d, &reg, 1, &id, 1, 100) == ESP_OK && id == 0x05) imu = d;
        else i2c_master_bus_rm_device(d);
    }
    if (!imu) return false;
    if (imu_write(0x02, 0x40) != ESP_OK || imu_write(0x03, 0x05) != ESP_OK || imu_write(0x08, 0x01) != ESP_OK) {  // +-2 g, ~125 Hz
        i2c_master_bus_rm_device(imu);
        imu = NULL;
        return false;
    }
    return true;
}

// Raw accelerometer, 16384 per g. False when there is no IMU or the read fails.
bool board_accel(int16_t xyz[3])
{
    if (!imu) return false;
    uint8_t reg = 0x35, b[6];
    if (i2c_master_transmit_receive(imu, &reg, 1, b, 6, 100) != ESP_OK) return false;
    for (int i = 0; i < 3; i++) xyz[i] = (int16_t)(b[2 * i] | (b[2 * i + 1] << 8));
    return true;
}

// Touch axes per rotation (the port turns the panel but not the touch). Rotations 90 and 270 follow the
// panel's pattern and are checked on hardware.
static const struct { bool swap, mx, my; } touch_rot[4] = {
    {1, 0, 1},  // 0: landscape (the base setup)
    {0, 1, 1},  // 90: portrait
    {1, 1, 0},  // 180: landscape, turned over
    {0, 0, 0},  // 270: portrait, turned over
};

void board_set_rotation(int rot)
{
    rot &= 3;
    lv_display_set_rotation(lv_display_get_default(), (lv_display_rotation_t)rot);
    esp_lcd_touch_set_swap_xy(touch_h, touch_rot[rot].swap);
    esp_lcd_touch_set_mirror_x(touch_h, touch_rot[rot].mx);
    esp_lcd_touch_set_mirror_y(touch_h, touch_rot[rot].my);
}

i2c_master_bus_handle_t board_init(void)
{
    backlight_init();

    // I2C bus shared by expander, touch, PMU, IMU, RTC, codec
    i2c_master_bus_handle_t i2c = NULL;
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &i2c));
    bus = i2c;
    lcd_reset(i2c);

    // SPI bus + panel
    spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCLK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = LCD_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LVGL_BUF_LINES * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t panel_io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = LCD_DC,
        .cs_gpio_num = -1,  // CS tied low on this board
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,  // ST7796 here ignores commands in mode 3
        .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &panel_io));

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = -1,  // reset done via expander
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,  // ponytail: tune on hardware
        .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7796(panel_io, &panel_cfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));  // ponytail: tune on hardware
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    // Touch (FT6336, polled, no INT/RST pins)
    esp_lcd_panel_io_handle_t touch_io = NULL;
    esp_lcd_panel_io_i2c_config_t touch_io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c, &touch_io_cfg, &touch_io));
    esp_lcd_touch_config_t touch_cfg = {
        .x_max = LCD_V_RES,  // raw touch axes (portrait 320x480): esp_lcd_touch mirrors first, then swaps
        .y_max = LCD_H_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .flags = {.swap_xy = 1, .mirror_x = 0, .mirror_y = 1},  // match the display; toggle both mirrors to turn it 180 degrees
    };
    esp_lcd_touch_handle_t touch = NULL;
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_ft5x06(touch_io, &touch_cfg, &touch));
    touch_h = touch;

    // LVGL
    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 9216;  // default 7168 left 1.5 KB free: spans, cJSON-driven rebuilds and snapshots are deep
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = panel_io,
        .panel_handle = panel,
        .buffer_size = LCD_H_RES * LVGL_BUF_LINES,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .rotation = {.swap_xy = true, .mirror_x = true, .mirror_y = true},  // landscape; clear both mirrors to turn it 180 degrees
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {.buff_dma = true, .swap_bytes = true},
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    assert(disp);
    const lvgl_port_touch_cfg_t lv_touch_cfg = {.disp = disp, .handle = touch};
    lv_indev_t *indev = lvgl_port_add_touch(&lv_touch_cfg);
    assert(indev);
    (void)indev;

    return i2c;
}
