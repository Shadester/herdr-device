#include <assert.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_io_expander_tca9554.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7796.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "board.h"
#include "herdr.h"
#include "nvs_flash.h"
#include "scan.h"

static const char *TAG = "app";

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

void herdr_backlight(bool on)
{
    bl_on = on;
    bl_apply();
}

// Brightness 1..100 %, applied now if the backlight is on.
void herdr_brightness(int pct)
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

void app_main(void)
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
    scan_init(i2c);
    beep_init(i2c);
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);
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

    if (lvgl_port_lock(0)) {
        herdr_ui_start();
        lvgl_port_unlock();
    }
    herdr_net_start();
    ESP_LOGI(TAG, "UI running");
}
