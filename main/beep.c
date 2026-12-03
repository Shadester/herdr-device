// Discreet "agent finished" chime through the ES8311 codec and the board's speaker header.
#include <math.h>
#include <string.h>

#include "board.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "herdr.h"

static const char *TAG = "beep";
#define RATE 16000
#define BEEP_VOLUME 55  // codec output volume 0-100: quiet on purpose

static esp_codec_dev_handle_t dev;
static TaskHandle_t task;

static int tone(int16_t *out, int n, float hz, float amp)
{
    for (int i = 0; i < n; i++) {
        float env = fminf(1.0f, fminf(i, n - 1 - i) / (RATE * 0.012f));  // 12 ms fade in/out: no click
        out[i] = (int16_t)(sinf(2 * (float)M_PI * hz * i / RATE) * amp * env * 32767);
    }
    return n;
}

static void beep_task(void *arg)
{
    static int16_t pcm[RATE / 4];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        esp_codec_dev_sample_info_t fs = {.sample_rate = RATE, .channel = 1, .bits_per_sample = 16};
        if (esp_codec_dev_open(dev, &fs) != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "codec open failed");
            continue;
        }
        esp_codec_dev_set_out_vol(dev, BEEP_VOLUME);
        int n = tone(pcm, RATE * 7 / 100, 1047.0f, 0.5f);  // C6 then E6
        n += tone(pcm + n, RATE * 11 / 100, 1319.0f, 0.5f);
        esp_codec_dev_write(dev, pcm, n * sizeof(int16_t));
        memset(pcm, 0, 1600);  // flush the DMA with silence before powering the DAC down
        esp_codec_dev_write(dev, pcm, 1600);
        esp_codec_dev_close(dev);
    }
}

void beep_init(i2c_master_bus_handle_t bus)
{
    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    if (i2s_new_channel(&cc, &tx, NULL) != ESP_OK) return;
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = AUDIO_MCLK, .bclk = AUDIO_BCLK, .ws = AUDIO_LRCK, .dout = AUDIO_DATA_TO_CODEC, .din = I2S_GPIO_UNUSED},
    };
    if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK) return;

    audio_codec_i2c_cfg_t ic = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&ic);
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
    es8311_codec_cfg_t ec = {
        .ctrl_if = ctrl, .gpio_if = gpio, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1, .use_mclk = true, .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
    };
    const audio_codec_if_t *codec = es8311_codec_new(&ec);
    audio_codec_i2s_cfg_t dc = {.port = I2S_NUM_0, .tx_handle = tx};
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&dc);
    esp_codec_dev_cfg_t cfg = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data};
    dev = esp_codec_dev_new(&cfg);
    if (!dev) {
        ESP_LOGW(TAG, "no codec");
        return;
    }
    xTaskCreate(beep_task, "beep", 4096, NULL, 3, &task);
}

void beep_done(void)
{
    if (task) xTaskNotifyGive(task);
}
