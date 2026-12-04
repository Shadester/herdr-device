// Pairing screen: camera preview and hints, shown in the body while the device scans for a code.
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

#include "ui_common.h"

static lv_obj_t *cam;  // preview canvas, NULL when not pairing
static uint16_t *cam_buf;
static lv_obj_t *hint_lbl, *scan_lbl;

bool ui_pairing_active(void)
{
    return cam != NULL;
}

void herdr_ui_pairing(const char *hint)
{
    if (!lvgl_port_lock(0)) return;
    if (hint && !cam) {
        ui_leave_portrait();
        ui_sig_ok = false;
        ui_agents_close();
        lv_obj_clean(ui_body);
        lv_obj_set_flex_flow(ui_body, LV_FLEX_FLOW_ROW);
        lv_obj_t *box = ui_plain(ui_body);
        lv_obj_set_size(box, 170, 224);
        if (!cam_buf) cam_buf = heap_caps_malloc(160 * 120 * 2, MALLOC_CAP_SPIRAM);
        cam = lv_canvas_create(box);
        // The camera is mounted upright for the board's portrait orientation, so the 160x120 frame is turned a
        // quarter turn into a 120x160 canvas (see herdr_ui_preview).
        lv_canvas_set_buffer(cam, cam_buf, 120, 160, LV_COLOR_FORMAT_RGB565);
        lv_image_set_pivot(cam, 0, 0);
        lv_image_set_scale(cam, 352);  // 120x160 px * 352/256 = 165x220 px
        lv_obj_t *col = ui_plain(ui_body);
        lv_obj_set_size(col, SCR_W - 170 - 16 - 8, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 8, 0);
        hint_lbl = ui_label(col, hint, COL_DIM);
        lv_label_set_long_mode(hint_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(hint_lbl, LV_PCT(100));
        scan_lbl = ui_label(col, "", COL_AMBER);
        lv_label_set_long_mode(scan_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(scan_lbl, LV_PCT(100));
    } else if (hint && cam) {
        lv_label_set_text(hint_lbl, hint);
    } else if (!hint && cam) {
        cam = NULL;
        scan_lbl = NULL;
        ui_sig_ok = false;
        lv_obj_clean(ui_body);
        lv_obj_set_flex_flow(ui_body, LV_FLEX_FLOW_COLUMN);
    }
    lvgl_port_unlock();
}

void herdr_ui_scan_status(const char *text)
{
    if (!lvgl_port_lock(50)) return;  // never hold up the camera loop
    if (scan_lbl) lv_label_set_text(scan_lbl, text);
    lvgl_port_unlock();
}

void herdr_ui_preview(const uint8_t *gray, int w, int h)
{
    if (!cam_buf || w != 160 || h != 120) return;
    if (!lvgl_port_lock(100)) {  // never block the scanner on the UI
        static unsigned skipped;
        if (skipped++ % 20 == 0) ESP_LOGW("ui", "preview: LVGL lock busy (%u skipped)", skipped);
        return;
    }
    if (cam) {
        // Clockwise in landscape, counter-clockwise when the device is turned over (rotation 180): the sensor's
        // top is at the left of the screen in the base landscape orientation.
        bool ccw = lv_display_get_rotation(NULL) == LV_DISPLAY_ROTATION_180;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t g = gray[y * w + x];
                int ox = ccw ? y : h - 1 - y, oy = ccw ? w - 1 - x : x;
                cam_buf[oy * h + ox] = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3);
            }
        }
        lv_obj_invalidate(cam);
    }
    lvgl_port_unlock();
}
