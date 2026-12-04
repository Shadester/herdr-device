#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "board.h"
#include "herdr.h"
#include "scan.h"
#include "ui.h"

static const char *TAG = "app";

void app_main(void)
{
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs);

    i2c_master_bus_handle_t i2c = board_init();
    scan_init(i2c);
    beep_init(i2c);

    // The UI never calls networking or audio itself: main wires them in.
    static const ui_hooks_t hooks = {
        .send_key = herdr_net_send_key,
        .forget = herdr_net_unpair,
        .chime = beep_done,
    };
    herdr_ui_start(&hooks);
    herdr_net_start();
    ESP_LOGI(TAG, "UI running");
}
