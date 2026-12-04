#pragma once

// Waveshare ESP32-S3-Touch-LCD-3.5-C. See CLAUDE.md for sources.
#define LCD_SCLK 5
#define LCD_MOSI 1
#define LCD_MISO 2
#define LCD_DC 3
#define LCD_BL 6
#define LCD_H_RES 480  // landscape (logical); the panel is 320x480 native
#define LCD_V_RES 320

#define I2C_SDA 8
#define I2C_SCL 7

// Audio (ES8311), as in Waveshare's ESP-IDF example: despite their "record/playback" comments, playback
// data leaves the ESP32 on GPIO 16 (I2S dout).
#define AUDIO_MCLK 12
#define AUDIO_BCLK 13
#define AUDIO_LRCK 15
#define AUDIO_DATA_TO_CODEC 16
#define AUDIO_DATA_FROM_CODEC 14

// Board bring-up (board.c): backlight, I2C, LCD reset, display, touch and the LVGL port.
// Returns the I2C bus shared by expander, touch, PMU, IMU, RTC, codec and camera.
#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"

i2c_master_bus_handle_t board_init(void);
void board_backlight(bool on);     // on/off at the current brightness
void board_brightness(int pct);    // 1..100, applied now if the backlight is on

// IMU (QMI8658) and screen rotation (board.c). Rotation 0 and 2 are landscape (0 is the USB-side-down base), 1 and 3
// portrait; the touch follows. The caller rebuilds its layout (sizes come from lv_display_get_*_resolution).
bool board_imu_init(void);             // false: no IMU found, board_accel then always fails
bool board_accel(int16_t xyz[3]);      // raw, 16384 per g
void board_set_rotation(int rot);      // 0..3 = LV_DISPLAY_ROTATION_0/90/180/270; LVGL lock held

// AXP2101 power rails (board.c). Both need board_init first.
int board_power_audio(void);          // ALDO1-4 on at 3.3 V; returns the rail register before, -1 on I2C failure
int board_power_camera(bool on);      // BLDO1/2 and the VBUS limits for the OV5640; returns 0 or an esp_err_t

// Camera (OV5640), parallel DVP; SCCB shares the I2C bus above.
#define CAM_XCLK 38
#define CAM_D0 45
#define CAM_D1 47
#define CAM_D2 48
#define CAM_D3 46
#define CAM_D4 42
#define CAM_D5 40
#define CAM_D6 39
#define CAM_D7 21
#define CAM_VSYNC 17
#define CAM_HREF 18
#define CAM_PCLK 41
