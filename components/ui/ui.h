// Status panel UI: the public API of the ui component. All functions take the LVGL lock themselves.
// Which screens exist and how they are built: ui_common.h.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// What the UI needs from the rest of the app. Set once in herdr_ui_start; main.c wires the real ones.
typedef struct {
    void (*send_key)(const char *id, const char *key);  // a tap, or {"watch"} requests; must not block
    void (*forget)(bool wifi_too);                      // long-press chooser: forget the Mac (and Wi-Fi)
    void (*chime)(void);                                // an agent went from working to done (also the volume preview)
    void (*alert)(void);                                // an agent started waiting for an answer
    void (*set_volume)(int vol, bool mute, bool save);  // speaker icon: 0..100, save = keep across reboots
    void (*get_volume)(int *vol, bool *mute);
} ui_hooks_t;

void herdr_ui_start(const ui_hooks_t *hooks);  // after board_init; hooks must outlive the UI
void herdr_ui_on_line(const char *json);       // one bridge line; any task
void herdr_ui_set_conn(const char *text);      // "wifi...", "ssh...", "live", "offline"
void herdr_ui_pairing(const char *hint);       // camera preview + hint text; NULL hides it
void herdr_ui_scan_status(const char *text);   // aiming hint under the camera preview
void herdr_ui_set_info(const char *text);      // footer line (IP, OTA token)
void herdr_ui_preview(const uint8_t *gray, int w, int h);  // 160x120 grayscale frame
void herdr_ui_demo_watch(const char *id);  // open an agent's screen locally, without asking the bridge (README screenshots)
void herdr_ui_demo_volume(bool open);  // open or close the volume screen (README screenshots)
void herdr_ui_demo_rotate(int rot, int hold_s);  // rotate now and hold off the IMU for hold_s seconds (README screenshots, /screen?rot=)
uint16_t *herdr_ui_screenshot(int *w, int *h);  // RGB565 snapshot of the screen (PSRAM); free with heap_caps_free
