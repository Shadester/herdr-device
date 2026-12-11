// Discreet "agent finished" chime through the ES8311 codec and the board's speaker header.
// Set up like Waveshare's ESP-IDF example (duplex I2S, codec in play+record mode, left open).
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "flash_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdatomic.h>

static const char *TAG = "beep";
#define RATE 48000
#define DEFAULT_VOLUME 40  // codec output volume 0-100: discreet on purpose (100 is very loud)

static esp_codec_dev_handle_t out_dev;
static TaskHandle_t task;
static char status[128] = "not started";
static _Atomic int vol = DEFAULT_VOLUME;
static atomic_bool muted;
static atomic_bool want_alert;  // which sound the next wake of beep_task plays

// Volume and mute live in NVS ("herdr": u8 "vol", u8 "mute"); flash_run because the caller may be any task.
typedef struct { int vol; bool mute; bool save; } vol_job_t;

static void vol_nvs(void *arg)
{
    vol_job_t *j = arg;
    nvs_handle_t h;
    if (nvs_open("herdr", j->save ? NVS_READWRITE : NVS_READONLY, &h) != ESP_OK) return;  // none saved yet: defaults
    if (j->save) {
        nvs_set_u8(h, "vol", (uint8_t)j->vol);
        nvs_set_u8(h, "mute", j->mute);
        nvs_commit(h);
    } else {
        uint8_t v;
        if (nvs_get_u8(h, "vol", &v) == ESP_OK && v <= 100) j->vol = v;
        if (nvs_get_u8(h, "mute", &v) == ESP_OK) j->mute = v;
    }
    nvs_close(h);
}

void audio_get_volume(int *v, bool *mute)
{
    *v = vol;
    *mute = muted;
}

void audio_set_volume(int v, bool mute, bool save)
{
    vol = v < 0 ? 0 : v > 100 ? 100 : v;
    muted = mute;
    if (save) {
        vol_job_t j = {vol, mute, true};
        flash_run(vol_nvs, &j);
    }
}

const char *audio_status(void) { return status; }

// A struck-bell note mixed into out[]: fundamental plus two quiet partials, 4 ms attack, exponential decay.
static void bell(int16_t *out, int total, int start, float hz, float amp, float decay_s)
{
    static const float partial[3][2] = {{1.0f, 1.0f}, {2.0f, 0.30f}, {3.0f, 0.10f}};  // {ratio, level}
    for (int i = 0; start + i < total; i++) {
        float t = (float)i / RATE;
        float env = fminf(1.0f, t / 0.004f) * expf(-t / decay_s);
        float v = 0;
        for (int k = 0; k < 3; k++) v += partial[k][1] * sinf(2 * (float)M_PI * hz * partial[k][0] * t);
        int mixed = out[start + i] + (int)(v * amp * env * 32767 / 1.4f);
        out[start + i] = (int16_t)(mixed > 32767 ? 32767 : mixed < -32768 ? -32768 : mixed);
    }
}

static void beep_task(void *arg)
{
    int16_t *pcm = heap_caps_malloc(sizeof(int16_t) * RATE, MALLOC_CAP_SPIRAM);  // 1 s: tones plus silence; not internal RAM
    if (!pcm) {
        snprintf(status, sizeof(status), "no memory for the chime");
        vTaskDelete(NULL);
    }
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int rc = esp_codec_dev_set_out_vol(out_dev, vol);
        bool alert = want_alert;
        int n = RATE * (alert ? 9 : 8) / 10;
        memset(pcm, 0, sizeof(int16_t) * n);
        if (alert) {  // 0.9 s: a falling pair, D6 then G5, repeated: the chime's notes the other way round
            for (int rep = 0; rep < 2; rep++) {
                bell(pcm, n, rep * RATE * 45 / 100, 1175.0f, 0.6f, 0.12f);
                bell(pcm, n, rep * RATE * 45 / 100 + RATE * 13 / 100, 784.0f, 0.6f, 0.16f);
            }
        } else {  // 0.8 s: a rising fifth, G5 then D6, the second note ringing over the first
            bell(pcm, n, 0, 784.0f, 0.6f, 0.12f);
            bell(pcm, n, RATE * 13 / 100, 1175.0f, 0.6f, 0.16f);
        }
        for (int i = 0; i < RATE / 100; i++) pcm[n - 1 - i] = (int16_t)(pcm[n - 1 - i] * i / (RATE / 100));  // fade the tail: no click
        int w = esp_codec_dev_write(out_dev, pcm, n * sizeof(int16_t));
        memset(pcm, 0, sizeof(int16_t) * RATE / 10);
        esp_codec_dev_write(out_dev, pcm, sizeof(int16_t) * RATE / 10);  // silence flushes the queue
        snprintf(status, sizeof(status), "played %d samples (vol %d, write %d)", n, rc, w);
        ESP_LOGI(TAG, "%s", status);
    }
}

void audio_init(i2c_master_bus_handle_t bus)
{
    vol_job_t j = {DEFAULT_VOLUME, false, false};
    flash_run(vol_nvs, &j);
    vol = j.vol;
    muted = j.mute;
    int ldo = board_power_audio();
    snprintf(status, sizeof(status), "ldo0x90 was 0x%02x", ldo & 0xff);

    i2s_chan_handle_t tx = NULL, rx = NULL;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = AUDIO_MCLK, .bclk = AUDIO_BCLK, .ws = AUDIO_LRCK, .dout = AUDIO_DATA_TO_CODEC, .din = AUDIO_DATA_FROM_CODEC},
    };
    if (i2s_new_channel(&cc, &tx, &rx) != ESP_OK || i2s_channel_init_std_mode(tx, &sc) != ESP_OK ||
        i2s_channel_init_std_mode(rx, &sc) != ESP_OK) {
        snprintf(status, sizeof(status), "i2s init failed");
        return;
    }
    i2s_channel_enable(tx);  // clocks must run before the ES8311 is configured
    i2s_channel_enable(rx);

    audio_codec_i2s_cfg_t dc = {.port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx};
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&dc);
    audio_codec_i2c_cfg_t ic = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
    const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&ic);
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
    es8311_codec_cfg_t ec = {
        .ctrl_if = ctrl, .gpio_if = gpio, .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = -1, .use_mclk = true, .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
    };
    const audio_codec_if_t *codec = es8311_codec_new(&ec);
    esp_codec_dev_cfg_t cfg = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec, .data_if = data};
    out_dev = esp_codec_dev_new(&cfg);
    cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    esp_codec_dev_handle_t in_dev = esp_codec_dev_new(&cfg);
    if (!out_dev || !in_dev) {
        snprintf(status, sizeof(status), "no codec (es8311 not found on i2c?)");
        ESP_LOGW(TAG, "%s", status);
        return;
    }
    esp_codec_set_disable_when_closed(out_dev, false);
    esp_codec_set_disable_when_closed(in_dev, false);
    esp_codec_dev_sample_info_t fs = {.sample_rate = RATE, .channel = 1, .bits_per_sample = 16};
    int o1 = esp_codec_dev_open(out_dev, &fs);
    int o2 = esp_codec_dev_open(in_dev, &fs);
    snprintf(status, sizeof(status), "ldo0x90 was 0x%02x; opened out %d in %d", ldo & 0xff, o1, o2);
    xTaskCreate(beep_task, "beep", 4096, NULL, 3, &task);
}

static void play(bool alert)
{
    if (muted) {  // volume 0 is still -50 dB, so mute has to stop the sound itself
        snprintf(status, sizeof(status), "muted");
        return;
    }
    want_alert = alert;
    if (task) xTaskNotifyGive(task);
}

void audio_chime(void) { play(false); }
void audio_alert(void) { play(true); }
