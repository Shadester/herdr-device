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
#define TCA9554_ADDR 0x20
#define TCA_PIN_LCD_RST 1  // expander pin 1 resets LCD and touch

// Audio (ES8311), as in Waveshare's ESP-IDF example: despite their "record/playback" comments, playback
// data leaves the ESP32 on GPIO 16 (I2S dout).
#define AUDIO_MCLK 12
#define AUDIO_BCLK 13
#define AUDIO_LRCK 15
#define AUDIO_DATA_TO_CODEC 16
#define AUDIO_DATA_FROM_CODEC 14
