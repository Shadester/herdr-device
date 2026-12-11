#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "app.h"
#include "audio.h"
#include "board.h"
#include "bridge_link.h"
#include "camera_scan.h"
#include "ui.h"

static const char *TAG = "app";

// Wiring. The components know nothing about each other above the board layer: the UI gets its outward
// calls as hooks, the camera scanner its preview sink as an observer.
void app_main(void)
{
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    i2c_master_bus_handle_t i2c = board_init();
    if (!board_imu_init()) ESP_LOGW(TAG, "no IMU: the screen will not auto-rotate");
    audio_init(i2c);

    static const scan_observer_t scan_obs = {
        .preview = herdr_ui_preview,
        .status = herdr_ui_scan_status,
    };
    scan_set_observer(&scan_obs);

    static const ui_hooks_t ui_hooks = {
        .send_key = link_send_key,
        .forget = supervisor_forget,
        .chime = audio_chime,
        .alert = audio_alert,
        .set_volume = audio_set_volume,
        .get_volume = audio_get_volume,
    };
    herdr_ui_start(&ui_hooks);
    supervisor_start();
    ESP_LOGI(TAG, "UI running");
}
