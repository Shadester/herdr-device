// herdr status panel frame: header (connection, usage meters), footer, theme and backlight, and the
// handling of each bridge line (see bridge/herdr_device.py). The screens live in ui_agents.c and
// ui_pair.c; see ui_common.h for the file map.
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"

#include "ui_common.h"
#include "ui_logic.h"

static const theme_t T_DARK = {0x0d1117, 0x161b22, 0x2b323b, 0xe6edf3, 0x8b949e, 0x2f81f7, 0x3fb950, 0xf85149, 0xd29922, 0x2d1618};
static const theme_t T_LIGHT = {0xf6f8fa, 0xffffff, 0xd0d7de, 0x1f2328, 0x656d76, 0x0969da, 0x1a7f37, 0xcf222e, 0x9a6700, 0xffebe9};
const theme_t *ui_theme = &T_DARK;

#define BRIGHT_DARK 100  // backlight %, tune by eye
#define BRIGHT_LIGHT 60

ui_hooks_t ui_hooks;
lv_obj_t *ui_scr, *ui_body, *ui_actbar;
bool ui_sig_ok;  // false = the next line rebuilds the body even if its content hash is unchanged
cJSON *ui_cur;

static lv_obj_t *alert_bar, *conn_dot, *conn_lbl, *wait_pill, *wait_lbl, *info_lbl;
// One usage meter: dim name, coloured percent (by level), dim reset time, bar below.
typedef struct { lv_obj_t *pct, *rst, *bar; } meter_t;
static meter_t m5, m7;
static char conn_text[32] = "starting", info_text[64];  // kept so a theme rebuild can restore them
static uint32_t sig_h;  // hash of the last rendered content; skip rebuild when unchanged

// ---------- forget dialog ----------

// Long-press on the status text opens a small chooser (child of the screen, so a theme rebuild removes it).
static lv_obj_t *forget_dlg;

static void on_forget(lv_event_t *e)
{
    int what = (int)(intptr_t)lv_event_get_user_data(e);  // 0 cancel, 1 pairing, 2 Wi-Fi and pairing
    lv_obj_delete_async(forget_dlg);
    forget_dlg = NULL;
    if (what) ui_hooks.forget(what == 2);
}

static void on_unpair(lv_event_t *e)
{
    if (forget_dlg) return;
    forget_dlg = lv_obj_create(ui_scr);
    lv_obj_set_size(forget_dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_radius(forget_dlg, 0, 0);
    lv_obj_set_style_border_width(forget_dlg, 0, 0);
    lv_obj_set_style_bg_color(forget_dlg, lv_color_hex(COL_BG), 0);
    lv_obj_set_flex_flow(forget_dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(forget_dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(forget_dlg, 10, 0);
    lv_obj_set_style_pad_hor(forget_dlg, 60, 0);
    lv_obj_set_scrollable(forget_dlg, false);
    lv_obj_t *t = ui_sized_label(forget_dlg, "Forget", COL_TEXT, F_LG);
    lv_obj_set_style_pad_bottom(t, 4, 0);
    static const struct { const char *text; int what; } opt[] = {
        {"Pairing only", 1}, {"Wi-Fi and pairing", 2}, {"Cancel", 0}};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = ui_button(forget_dlg, opt[i].text, i == 1 ? COL_RED_BG : COL_CARD, i == 1 ? COL_RED : COL_TEXT, 0,
                                (void *)(intptr_t)opt[i].what, on_forget);
        lv_obj_set_width(b, LV_PCT(100));
    }
}

// ---------- volume ----------

// The speaker icon (top right) opens a small screen: slider, mute switch, OK. Slider and switch apply at
// once (releasing the slider plays the chime as a preview); OK keeps the setting across reboots.
static lv_obj_t *vol_icon_lbl, *vol_dlg, *vol_slider, *vol_val, *vol_sw;

static void vol_icon_update(void)
{
    int v;
    bool m;
    ui_hooks.get_volume(&v, &m);
    lv_label_set_text(vol_icon_lbl, m ? LV_SYMBOL_MUTE : v > 50 ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_VOLUME_MID);
}

static void vol_apply(bool save)
{
    ui_hooks.set_volume(lv_slider_get_value(vol_slider), lv_obj_has_state(vol_sw, LV_STATE_CHECKED), save);
}

static void on_vol_slider(lv_event_t *e)
{
    lv_label_set_text_fmt(vol_val, "%d%%", (int)lv_slider_get_value(vol_slider));
    vol_apply(false);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) ui_hooks.chime();
}

static void on_vol_mute(lv_event_t *e)
{
    (void)e;
    vol_apply(false);
}

static void close_volume(bool save)
{
    if (!vol_dlg) return;
    if (save) vol_apply(true);
    lv_obj_delete_async(vol_dlg);
    vol_dlg = NULL;
    vol_icon_update();
}

static void on_vol_ok(lv_event_t *e)
{
    (void)e;
    close_volume(true);
}

static void open_volume(void)
{
    if (vol_dlg || forget_dlg) return;
    int v;
    bool m;
    ui_hooks.get_volume(&v, &m);
    vol_dlg = lv_obj_create(ui_scr);
    lv_obj_set_size(vol_dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_radius(vol_dlg, 0, 0);
    lv_obj_set_style_border_width(vol_dlg, 0, 0);
    lv_obj_set_style_bg_color(vol_dlg, lv_color_hex(COL_BG), 0);
    lv_obj_set_flex_flow(vol_dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(vol_dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(vol_dlg, 14, 0);
    lv_obj_set_style_pad_hor(vol_dlg, 40, 0);
    lv_obj_set_scrollable(vol_dlg, false);

    lv_obj_t *title = ui_plain(vol_dlg);  // "Volume" left, the value right
    lv_obj_set_size(title, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(title, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(title, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_sized_label(title, LV_SYMBOL_VOLUME_MAX "  Volume", COL_TEXT, F_LG);
    vol_val = ui_sized_label(title, "", COL_DIM, F_LG);
    lv_label_set_text_fmt(vol_val, "%d%%", v);

    vol_slider = lv_slider_create(vol_dlg);
    lv_obj_set_width(vol_slider, LV_PCT(100));
    lv_obj_set_height(vol_slider, 12);
    lv_slider_set_range(vol_slider, 0, 100);
    lv_slider_set_value(vol_slider, v, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(vol_slider, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_bg_color(vol_slider, lv_color_hex(COL_BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(vol_slider, lv_color_hex(COL_BLUE), LV_PART_KNOB);
    lv_obj_set_style_pad_all(vol_slider, 8, LV_PART_KNOB);  // a knob big enough for a finger
    lv_obj_add_event_cb(vol_slider, on_vol_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(vol_slider, on_vol_slider, LV_EVENT_RELEASED, NULL);

    lv_obj_t *mute = ui_plain(vol_dlg);  // "Mute" left, the switch right
    lv_obj_set_size(mute, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(mute, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(mute, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ui_sized_label(mute, LV_SYMBOL_MUTE "  Mute", COL_TEXT, F_LG);
    vol_sw = lv_switch_create(mute);
    lv_obj_set_style_bg_color(vol_sw, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_bg_color(vol_sw, lv_color_hex(COL_RED), LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (m) lv_obj_add_state(vol_sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(vol_sw, on_vol_mute, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *ok = ui_button(vol_dlg, "OK", COL_BLUE, 0xffffff, 0, NULL, on_vol_ok);
    lv_obj_set_width(ok, LV_PCT(100));
}

static void on_vol_icon(lv_event_t *e)
{
    (void)e;
    open_volume();
}

void herdr_ui_demo_volume(bool open)
{
    if (!lvgl_port_lock(0)) return;
    if (open) open_volume();
    else close_volume(false);
    lvgl_port_unlock();
}

// ---------- waiting alert ----------

static void pulse_cb(void *obj, int32_t v)
{
    lv_obj_set_style_bg_opa(obj, v, 0);
}

static void set_waiting(int n)
{
    if (n) {
        lv_label_set_text_fmt(wait_lbl, "%d waiting", n);
        lv_obj_set_hidden(wait_pill, false);
        if (lv_obj_is_hidden(alert_bar)) {  // new alert: start the pulse
            lv_obj_set_hidden(alert_bar, false);
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, alert_bar);
            lv_anim_set_exec_cb(&a, pulse_cb);
            lv_anim_set_values(&a, 60, 255);
            lv_anim_set_duration(&a, 700);
            lv_anim_set_playback_duration(&a, 700);
            lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
            lv_anim_start(&a);
        }
    } else {
        lv_anim_delete(alert_bar, pulse_cb);
        lv_obj_set_hidden(alert_bar, true);
        lv_obj_set_hidden(wait_pill, true);
    }
}

// ---------- backlight ----------

// Screen follows the Mac: the bridge reports when the Mac's display is asleep. A touch or a newly
// blocked agent lights it for WAKE_MS. No fresh line: stay on for two minutes so a problem is seen, then
// off (the Mac is most likely asleep). See ui_backlight_on.
#define WAKE_MS 30000
static atomic_bool mac_asleep;  // written by the ssh task, read by the LVGL timer
static _Atomic uint32_t last_line_ms, wake_until_ms;

static void backlight_timer(lv_timer_t *t)
{
    (void)t;
    uint32_t now = lv_tick_get();
    bool on = ui_backlight_on(mac_asleep, now - last_line_ms, lv_display_get_inactive_time(NULL) < WAKE_MS,
                              (int32_t)(wake_until_ms - now), ui_pairing_active());
    static int last = -1;
    if (on != last) board_backlight(on);
    last = on;
}

// ---------- meters and frame ----------

static void set_meter(meter_t *m, int pct, const char *reset)
{
    if (pct < 0) {
        lv_label_set_text(m->pct, "--");
        lv_obj_set_style_text_color(m->pct, lv_color_hex(COL_DIM), 0);
        lv_label_set_text(m->rst, "");
        lv_bar_set_value(m->bar, 0, LV_ANIM_OFF);
        return;
    }
    uint32_t c = ui_level_color(pct);
    lv_label_set_text_fmt(m->pct, "%d%%", pct);
    lv_obj_set_style_text_color(m->pct, lv_color_hex(c), 0);
    if (reset && *reset) lv_label_set_text_fmt(m->rst, LV_SYMBOL_REFRESH "  %s", reset);
    else lv_label_set_text(m->rst, "");
    lv_bar_set_value(m->bar, pct, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(m->bar, lv_color_hex(c), LV_PART_INDICATOR);
}

static lv_obj_t *meter_bar(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *b = lv_bar_create(parent);
    lv_obj_set_size(b, 120, 6);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, x, y + 30);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, 3, 0);
    lv_obj_set_style_radius(b, 3, LV_PART_INDICATOR);
    return b;
}

static void make_meter(meter_t *m, const char *name, int x, int y)
{
    lv_obj_t *row = ui_plain(ui_scr);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 24);  // grows with the reset text, no clipping
    lv_obj_align(row, LV_ALIGN_TOP_LEFT, x, y + 3);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, 5, 0);
    lv_obj_set_clickable(row, false);
    ui_sized_label(row, name, COL_DIM, F_SM);
    m->pct = ui_sized_label(row, "--", COL_DIM, F_LG);
    m->rst = ui_sized_label(row, "", COL_DIM, F_SM);
    m->bar = meter_bar(ui_scr, x, y);
}

static void build_screen(void)
{
    lv_obj_set_style_bg_color(ui_scr, lv_color_hex(COL_BG), 0);
    lv_obj_set_scrollable(ui_scr, false);

    conn_dot = lv_obj_create(ui_scr);
    lv_obj_set_size(conn_dot, 8, 8);
    lv_obj_set_style_radius(conn_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(conn_dot, 0, 0);
    lv_obj_set_style_bg_color(conn_dot, lv_color_hex(COL_RED), 0);
    lv_obj_align(conn_dot, LV_ALIGN_TOP_LEFT, 12, 17);
    conn_lbl = ui_sized_label(ui_scr, "starting", COL_DIM, F_MD);
    // Landscape: the meters start at x=150, so cut long texts, do not overlap them. Portrait: the meters are on row two.
    lv_obj_set_width(conn_lbl, UI_PORTRAIT ? SCR_W - 80 : 118);  // portrait: room for the speaker icon
    lv_label_set_long_mode(conn_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(conn_lbl, LV_ALIGN_TOP_LEFT, 28, 12);
    lv_obj_t *hit = lv_obj_create(ui_scr);  // long-press the status text to forget Wi-Fi / the Mac
    lv_obj_set_size(hit, 140, 40);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hit, 0, 0);
    lv_obj_align(hit, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_event_cb(hit, on_unpair, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_move_background(hit);

    wait_pill = lv_obj_create(ui_scr);
    lv_obj_set_size(wait_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(wait_pill, lv_color_hex(COL_RED), 0);
    lv_obj_set_style_radius(wait_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(wait_pill, 0, 0);
    lv_obj_set_style_pad_hor(wait_pill, 10, 0);
    lv_obj_set_style_pad_ver(wait_pill, 0, 0);
    lv_obj_set_scrollable(wait_pill, false);
    wait_lbl = ui_sized_label(wait_pill, "", 0xffffff, F_MD);
    lv_obj_center(wait_lbl);
    lv_obj_align(wait_pill, LV_ALIGN_BOTTOM_RIGHT, -6, -1);  // footer: the header row is full
    lv_obj_set_hidden(wait_pill, true);

    if (UI_PORTRAIT) {
        make_meter(&m5, "5h", 8, 36);
        make_meter(&m7, "7d", SCR_W / 2 + 4, 36);
    } else {
        make_meter(&m5, "5h", 150, 0);
        make_meter(&m7, "7d", 290, 0);
    }

    alert_bar = lv_obj_create(ui_scr);  // pulses red while anything is waiting
    lv_obj_set_size(alert_bar, SCR_W, 4);
    lv_obj_set_style_bg_color(alert_bar, lv_color_hex(COL_RED), 0);
    lv_obj_set_style_border_width(alert_bar, 0, 0);
    lv_obj_set_style_radius(alert_bar, 0, 0);
    lv_obj_align(alert_bar, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_hidden(alert_bar, true);

    info_lbl = ui_sized_label(ui_scr, "", COL_DIM, F_SM);
    if (UI_PORTRAIT) lv_obj_align(info_lbl, LV_ALIGN_BOTTOM_LEFT, 8, -4);  // the wait pill is bottom right
    else lv_obj_align(info_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);

    ui_body = lv_obj_create(ui_scr);
    lv_obj_set_size(ui_body, SCR_W, SCR_H - HDR_H - FOOT_H);
    lv_obj_align(ui_body, LV_ALIGN_TOP_LEFT, 0, HDR_H);
    lv_obj_set_style_bg_opa(ui_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ui_body, 0, 0);
    lv_obj_set_style_pad_all(ui_body, 8, 0);
    lv_obj_set_flex_flow(ui_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ui_body, 8, 0);

    ui_actbar = lv_obj_create(ui_scr);  // fixed above the footer while an agent's screen is open
    lv_obj_set_size(ui_actbar, SCR_W, ACT_H);
    lv_obj_align(ui_actbar, LV_ALIGN_BOTTOM_MID, 0, -FOOT_H);
    lv_obj_set_style_bg_color(ui_actbar, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_border_width(ui_actbar, 0, 0);
    lv_obj_set_style_radius(ui_actbar, 0, 0);
    lv_obj_set_style_pad_all(ui_actbar, 8, 0);
    lv_obj_set_scrollable(ui_actbar, false);
    lv_obj_set_flex_flow(ui_actbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(ui_actbar, 8, 0);
    lv_obj_set_hidden(ui_actbar, true);

    lv_obj_t *vol = ui_plain(ui_scr);  // speaker icon, top right; created last so the alert bar does not cover it
    lv_obj_set_size(vol, 44, 40);
    lv_obj_align(vol, LV_ALIGN_TOP_RIGHT, -2, 2);
    lv_obj_add_event_cb(vol, on_vol_icon, LV_EVENT_CLICKED, NULL);
    vol_icon_lbl = ui_sized_label(vol, "", COL_DIM, F_LG);
    lv_obj_center(vol_icon_lbl);
    vol_icon_update();
}

static void apply_usage(cJSON *usage)
{
    if (cJSON_IsObject(usage)) {
        cJSON *h5 = cJSON_GetObjectItem(usage, "h5"), *d7 = cJSON_GetObjectItem(usage, "d7");
        set_meter(&m5, h5 ? h5->valueint : -1, cJSON_GetStringValue(cJSON_GetObjectItem(usage, "h5_reset")));
        set_meter(&m7, d7 ? d7->valueint : -1, cJSON_GetStringValue(cJSON_GetObjectItem(usage, "d7_reset")));
    } else {
        set_meter(&m5, -1, NULL);
        set_meter(&m7, -1, NULL);
    }
}

static int prev_waiting;  // waiting agents in the last line

// Rebuild the whole screen (theme or rotation). redraw: also put the last bridge line back at once; a theme
// change inside on_line leaves that to the line being handled.
static void rebuild(bool redraw)
{
    ui_agents_widgets_gone();
    forget_dlg = NULL;
    vol_dlg = NULL;
    lv_obj_clean(ui_scr);  // also stops the alert pulse (its target is deleted)
    build_screen();
    lv_label_set_text(conn_lbl, conn_text);
    lv_obj_set_style_bg_color(conn_dot, lv_color_hex(!strcmp(conn_text, "live") ? COL_GREEN : COL_RED), 0);
    lv_label_set_text(info_lbl, info_text);
    ui_sig_ok = false;  // body re-renders with the new colours and size
    if (!redraw) return;
    apply_usage(ui_cur ? cJSON_GetObjectItem(ui_cur, "usage") : NULL);
    set_waiting(prev_waiting);
    if (ui_cur) {
        ui_sig_ok = true;
        ui_agents_render();
    }
}

// Switch palette and rebuild the whole screen (only while not pairing: the camera preview lives in the body).
static void set_theme(bool dark)
{
    if (ui_pairing_active() || dark == (ui_theme == &T_DARK)) return;
    ui_theme = dark ? &T_DARK : &T_LIGHT;
    board_brightness(dark ? BRIGHT_DARK : BRIGHT_LIGHT);
    rebuild(false);
}

// ---------- rotation ----------

// The IMU turns the screen: landscape either way up, or portrait. Pairing stays landscape (the camera
// preview does not turn), so it blocks changes and asks for landscape when it starts.
static ui_orient_t orient;
static uint32_t hold_until_ms;  // a demo rotation holds off the IMU until then
static bool hold;

static void rotate(int rot)  // LVGL lock held
{
    board_set_rotation(rot);
    orient.cur = rot;
    orient.count = 0;
    rebuild(true);
}

void ui_leave_portrait(void)
{
    if (orient.cur & 1) rotate(0);
}

static void imu_timer(lv_timer_t *t)
{
    (void)t;
    if (ui_pairing_active() || (hold && (int32_t)(hold_until_ms - lv_tick_get()) > 0)) return;
    int16_t a[3];
    if (!board_accel(a)) return;
    int r = ui_orient_step(&orient, a[0], a[1], a[2]);
    if (r >= 0) rotate(r);
}

void herdr_ui_demo_rotate(int rot, int hold_s)
{
    if (!lvgl_port_lock(0)) return;
    hold = true;
    hold_until_ms = lv_tick_get() + hold_s * 1000;
    if (rot != orient.cur) rotate(rot);
    lvgl_port_unlock();
}

// ---------- bridge lines ----------

void herdr_ui_on_line(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return;
    cJSON *agents = cJSON_GetObjectItem(root, "agents");
    cJSON *view = cJSON_GetObjectItem(root, "view");
    cJSON *usage = cJSON_GetObjectItem(root, "usage");
    const char *err = cJSON_GetStringValue(cJSON_GetObjectItem(root, "error"));

    if (!lvgl_port_lock(0)) {
        cJSON_Delete(root);
        return;
    }
    cJSON *dark = cJSON_GetObjectItem(root, "dark");  // Mac appearance; absent = keep the current theme
    if (cJSON_IsBool(dark)) set_theme(cJSON_IsTrue(dark));

    int waiting, age_sum;
    ui_agents_line(agents, &waiting, &age_sum);
    set_waiting(waiting);
    if (waiting > prev_waiting) wake_until_ms = lv_tick_get() + WAKE_MS;
    prev_waiting = waiting;
    cJSON *asleep = cJSON_GetObjectItem(root, "asleep");
    mac_asleep = cJSON_IsBool(asleep) && cJSON_IsTrue(asleep);
    last_line_ms = lv_tick_get();

    apply_usage(usage);

    ui_agents_keep_watch(agents, view);

    // Rebuild the body only when something that shows on it changed.
    uint32_t h = ui_hash_init();
    char *a = cJSON_PrintUnformatted(agents);
    char *b = cJSON_PrintUnformatted(view);
    char tail[40];
    snprintf(tail, sizeof(tail), "|%d|%s", age_sum, ui_agents_state());
    h = ui_hash(h, a ? a : "");
    h = ui_hash(h, b ? b : "");
    h = ui_hash(h, err ? err : "");
    h = ui_hash(h, tail);
    cJSON_free(a);
    cJSON_free(b);

    cJSON_Delete(ui_cur);
    ui_cur = root;
    if (!ui_sig_ok || h != sig_h) {
        sig_h = h;
        ui_sig_ok = true;
        ui_agents_render();
    }
    lvgl_port_unlock();
}

void herdr_ui_set_conn(const char *text)
{
    if (!lvgl_port_lock(0)) return;
    strlcpy(conn_text, text, sizeof(conn_text));
    if (conn_lbl) {
        lv_label_set_text(conn_lbl, text);
        bool live = !strcmp(text, "live");
        lv_obj_set_style_bg_color(conn_dot, lv_color_hex(live ? COL_GREEN : COL_RED), 0);
        if (!live && !ui_pairing_active()) {  // stale agents must not look current
            ui_sig_ok = false;
            ui_agents_close();
            cJSON_Delete(ui_cur);
            ui_cur = NULL;
            set_waiting(0);
            lv_obj_clean(ui_body);
        }
    }
    lvgl_port_unlock();
}

void herdr_ui_set_info(const char *text)
{
    strlcpy(info_text, text, sizeof(info_text));
    if (lvgl_port_lock(0)) {
        lv_label_set_text(info_lbl, text);
        lvgl_port_unlock();
    }
}

void herdr_ui_start(const ui_hooks_t *hooks)
{
    ui_hooks = *hooks;
    if (!lvgl_port_lock(0)) return;
    ui_scr = lv_screen_active();
    last_line_ms = lv_tick_get();
    lv_timer_create(backlight_timer, 500, NULL);
    lv_timer_create(imu_timer, 200, NULL);
    ui_widgets_init();
    build_screen();
    lvgl_port_unlock();
}

// Debug: snapshot of the active screen as RGB565 in PSRAM. Caller frees with heap_caps_free.
uint16_t *herdr_ui_screenshot(int *w, int *h)
{
    *w = lv_display_get_horizontal_resolution(NULL);
    *h = lv_display_get_vertical_resolution(NULL);
    uint32_t stride = lv_draw_buf_width_to_stride(*w, LV_COLOR_FORMAT_RGB565);
    uint32_t size = stride * *h;
    void *mem = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!mem) return NULL;
    lv_draw_buf_t db;
    lv_draw_buf_init(&db, *w, *h, LV_COLOR_FORMAT_RGB565, stride, mem, size);
    bool ok = false;
    if (lvgl_port_lock(2000)) {
        ok = lv_snapshot_take_to_draw_buf(lv_screen_active(), LV_COLOR_FORMAT_RGB565, &db) == LV_RESULT_OK;
        lvgl_port_unlock();
    }
    if (!ok) { heap_caps_free(mem); return NULL; }
    return mem;
}
