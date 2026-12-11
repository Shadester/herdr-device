// Agent list (blocked first, red, with how long they have waited) and, after a tap, one agent's screen:
// the prompt's question with tappable option cards, or the screen tail, and a fixed action bar.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_lvgl_port.h"

#include "ui_common.h"
#include "ui_logic.h"

static char watch_id[16];  // agent whose screen is open ("" = list)
static char row_ids[UI_MAX_AGENTS][16];
static bool more_keys;     // action bar shows the raw key row
static ui_age_t ages;      // how long each agent has been blocked, for "waiting 2m"
static ui_chime_t chimes;

// The tail box is rebuilt on every change (the thinking counter ticks each second). Keep the reader's
// scroll position: only follow the newest line when they were already at the bottom.
static lv_obj_t *tail_box;
static int32_t tail_y;
static bool tail_follow = true;

static void tail_remember(void)
{
    if (tail_box && lv_obj_is_valid(tail_box)) {
        tail_y = lv_obj_get_scroll_y(tail_box);
        tail_follow = lv_obj_get_scroll_bottom(tail_box) <= 8;
    }
    tail_box = NULL;
}

// ---------- per bridge line ----------

void ui_agents_line(cJSON *agents, int *waiting, int *age_sum)
{
    uint32_t now = lv_tick_get();
    *waiting = *age_sum = 0;
    ui_age_begin(&ages);
    ui_chime_begin(&chimes);
    cJSON *a;
    cJSON_ArrayForEach(a, agents) {
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(a, "status"));
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
        if (!st || !id) continue;
        if (!strcmp(st, "blocked")) ui_age_blocked(&ages, id, now);
        ui_sound_t sound = ui_chime_update(&chimes, id, st);
        if (sound == UI_SOUND_DONE) ui_hooks.chime();
        else if (sound == UI_SOUND_WAIT) ui_hooks.alert();
    }
    ui_age_end(&ages);
    ui_chime_end(&chimes);
    cJSON_ArrayForEach(a, agents) {
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(a, "status"));
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
        if (st && id && !strcmp(st, "blocked")) {
            (*waiting)++;
            *age_sum += ui_age_minutes(&ages, id, now);
        }
    }
}

void ui_agents_keep_watch(cJSON *agents, cJSON *view)
{
    if (!watch_id[0]) return;
    bool present = false;
    cJSON *ag;
    cJSON_ArrayForEach(ag, agents) {
        const char *aid = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "id"));
        if (aid && !strcmp(aid, watch_id)) present = true;
    }
    if (!present) {  // agent closed
        watch_id[0] = 0;
        ui_sig_ok = false;
    } else if (!cJSON_IsObject(view)) {  // bridge restarted: ask again
        ui_hooks.send_key(watch_id, "watch");
    }
}

void ui_agents_close(void)
{
    watch_id[0] = 0;
    ui_set_view_mode(false);
}

// A theme change deletes every widget. A stale tail_box could match a new object at the same address,
// so forget it explicitly instead of trusting lv_obj_is_valid.
void ui_agents_widgets_gone(void)
{
    tail_box = NULL;
}

void herdr_ui_demo_watch(const char *id)
{
    if (!lvgl_port_lock(0)) return;
    strlcpy(watch_id, id, sizeof(watch_id));
    tail_follow = true;
    more_keys = false;
    ui_sig_ok = false;
    lvgl_port_unlock();
}

const char *ui_agents_state(void)
{
    static char s[24];
    snprintf(s, sizeof(s), "%s|%d", watch_id, more_keys);
    return s;
}

// ---------- events ----------

static void rerender(void *arg)  // lv_async_call: runs in the LVGL task, lock held
{
    if (ui_cur) ui_agents_render();
}

static void on_key(lv_event_t *e)
{
    const char *key = lv_event_get_user_data(e);
    ui_hooks.send_key(watch_id, key);
    lv_obj_add_state(lv_event_get_target(e), LV_STATE_DISABLED);  // one tap per prompt state; a fresh line rebuilds
    ui_sig_ok = false;
}

static void on_row(lv_event_t *e)
{
    const char *id = row_ids[(intptr_t)lv_event_get_user_data(e)];
    strlcpy(watch_id, id, sizeof(watch_id));
    tail_follow = true;
    more_keys = false;
    ui_hooks.send_key(id, "watch");
    ui_sig_ok = false;
    lv_async_call(rerender, NULL);
}

static void on_back(lv_event_t *e)
{
    watch_id[0] = 0;
    more_keys = false;
    ui_hooks.send_key("", "watch");
    ui_sig_ok = false;
    lv_async_call(rerender, NULL);
}

static void on_more(lv_event_t *e)
{
    more_keys = !more_keys;
    ui_sig_ok = false;
    lv_async_call(rerender, NULL);
}

// ---------- widgets ----------

// Action bar contents depend on the prompt kind; "More" swaps in the raw keys.
static void set_actions(bool multi, bool has_opts)
{
    lv_obj_clean(ui_actbar);
    if (more_keys) {
        ui_button(ui_actbar, LV_SYMBOL_LEFT, COL_CARD, COL_TEXT, 1, "left", on_key);
        ui_button(ui_actbar, LV_SYMBOL_RIGHT, COL_CARD, COL_TEXT, 1, "right", on_key);
        ui_button(ui_actbar, LV_SYMBOL_UP, COL_CARD, COL_TEXT, 1, "up", on_key);
        ui_button(ui_actbar, LV_SYMBOL_DOWN, COL_CARD, COL_TEXT, 1, "down", on_key);
        ui_button(ui_actbar, LV_SYMBOL_NEW_LINE, COL_GREEN, 0xffffff, 1, "enter", on_key);
        ui_button(ui_actbar, LV_SYMBOL_KEYBOARD, COL_LINE, COL_TEXT, 1, "more", on_more);
        return;
    }
    ui_button(ui_actbar, LV_SYMBOL_CLOSE " Esc", COL_RED_BG, COL_RED, 1, "esc", on_key);
    if (multi) ui_button(ui_actbar, "Next " LV_SYMBOL_RIGHT, COL_BLUE, 0xffffff, 2, "right", on_key);
    else if (!has_opts) ui_button(ui_actbar, "Enter " LV_SYMBOL_NEW_LINE, COL_GREEN, 0xffffff, 2, "enter", on_key);
    ui_button(ui_actbar, LV_SYMBOL_KEYBOARD, COL_LINE, COL_TEXT, has_opts && !multi ? 2 : 1, "more", on_more);
}

static void show_agents(cJSON *agents)
{
    uint32_t now = lv_tick_get();
    // "multi": agents from other machines are listed too, so every row says where it runs (Local or the
    // machine's name). With only local agents the name is left out.
    bool multi = cJSON_IsTrue(cJSON_GetObjectItem(ui_cur, "multi"));
    int idx = 0;
    // Blocked agents first (they are why you are looking at this), then done, then working, then idle (the
    // bridge's order: this Mac, then each saved machine).
    for (int pass = 0; pass < 4; pass++) {
        cJSON *a;
        cJSON_ArrayForEach(a, agents) {
            if (idx >= UI_MAX_AGENTS) return;
            const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(a, "title"));
            const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(a, "status"));
            const char *rid = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
            if (!title || !st || !rid) continue;
            bool blocked = ui_status_parse(st) == UI_ST_BLOCKED;
            ui_status_t kind = ui_status_parse(st);
            if ((kind == UI_ST_BLOCKED ? 0 : kind == UI_ST_DONE ? 1 : kind == UI_ST_WORKING ? 2 : 3) != pass) continue;
            strlcpy(row_ids[idx], rid, sizeof(row_ids[idx]));

            lv_obj_t *row = ui_card(ui_body, blocked ? COL_RED_BG : COL_CARD, blocked ? COL_RED : COL_LINE);
            lv_obj_set_height(row, 62);
            lv_obj_add_event_cb(row, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
            idx++;

            lv_obj_t *dot = lv_obj_create(row);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(ui_status_color(st)), 0);
            lv_obj_align(dot, LV_ALIGN_LEFT_MID, 0, 0);

            lv_obj_t *t = ui_sized_label(row, title, COL_TEXT, F_LG);
            lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
            lv_obj_set_width(t, SCR_W - 160);
            cJSON *ctx = cJSON_GetObjectItem(a, "ctx"), *cp = cJSON_GetObjectItem(a, "ctx_pct");
            const char *mach = cJSON_GetStringValue(cJSON_GetObjectItem(a, "mach"));
            bool show_mach = multi && mach && *mach;
            bool two_lines = cJSON_IsNumber(ctx) || show_mach;
            lv_obj_align(t, LV_ALIGN_LEFT_MID, 22, two_lines ? -10 : 0);
            if (two_lines) {  // second line: context tokens and fill
                lv_obj_t *line = ui_plain(row);
                lv_obj_set_size(line, SCR_W - 160, 16);
                lv_obj_align(line, LV_ALIGN_LEFT_MID, 22, 12);
                lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
                lv_obj_set_style_pad_column(line, 8, 0);
                lv_obj_set_clickable(line, false);
                if (show_mach) ui_sized_label(line, mach, COL_BLUE, F_SM);
                if (cJSON_IsNumber(ctx)) {
                    char tk[24];
                    snprintf(tk, sizeof(tk), "%dk", (int)(ctx->valuedouble / 1000));
                    ui_sized_label(line, tk, COL_DIM, F_SM);
                    int pct = cJSON_IsNumber(cp) ? cp->valueint : 0;
                    char pc[8];
                    snprintf(pc, sizeof(pc), "%d%%", pct);
                    ui_sized_label(line, pc, ui_level_color(pct), F_SM);
                }
            }

            char sub[24];
            int m = blocked ? ui_age_minutes(&ages, rid, now) : 0;
            if (blocked && m > 0) snprintf(sub, sizeof(sub), "waiting %dm", m);
            else snprintf(sub, sizeof(sub), "%s", blocked ? "waiting" : st);
            lv_obj_t *chip = ui_sized_label(row, sub, ui_status_color(st), F_MD);
            lv_obj_align(chip, LV_ALIGN_RIGHT_MID, 0, 0);
        }
    }
}

// One option card: number/checkbox badge, label, dim description. Tapping sends its digit.
static void option_card(const char *key, const char *text, bool multi)
{
    static const char *digits[] = {"", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    ui_opt_t o;
    ui_opt_parse(text, &o);

    uint32_t accent = COL_LINE;
    if (!multi && !strncmp(o.title, "Yes", 3)) accent = COL_GREEN;
    else if (!multi && !strncmp(o.title, "No", 2)) accent = COL_RED;
    else if (!multi) accent = COL_BLUE;
    if (o.checked) accent = COL_GREEN;

    lv_obj_t *c = ui_card(ui_body, COL_CARD, accent);
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(c, 52, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, 10, 0);
    lv_obj_add_event_cb(c, on_key, LV_EVENT_CLICKED, (void *)digits[key[0] - '0']);

    lv_obj_t *badge = lv_obj_create(c);
    lv_obj_set_size(badge, 28, 28);
    lv_obj_set_style_radius(badge, multi ? 6 : LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(o.checked ? COL_GREEN : COL_LINE), 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_set_scrollable(badge, false);
    lv_obj_set_clickable(badge, false);
    lv_obj_t *bl = ui_sized_label(badge, o.checked ? LV_SYMBOL_OK : key, 0xffffff, F_MD);
    lv_obj_center(bl);

    lv_obj_t *col = ui_plain(c);
    lv_obj_set_width(col, SCR_W - 90);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_clickable(col, false);
    lv_obj_t *tt = ui_sized_label(col, o.title, COL_TEXT, F_MD);
    lv_label_set_long_mode(tt, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(tt, LV_PCT(100));
    if (o.desc && *o.desc) {
        lv_obj_t *dl = ui_sized_label(col, o.desc, COL_DIM, F_SM);
        lv_label_set_long_mode(dl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(dl, LV_PCT(100));
    }
}

// The screen tail like a terminal, in colour and monospace.
static void show_tail(cJSON *v)
{
    lv_obj_t *box = ui_card(ui_body, TAIL_BG, COL_LINE);
    lv_obj_set_height(box, SCR_H - HDR_H - FOOT_H - ACT_H - 16 - 8 - 36);
    lv_obj_set_scrollable(box, true);
    lv_obj_set_style_pad_all(box, 8, 0);
    lv_obj_t *sg = lv_spangroup_create(box);
    lv_obj_set_width(sg, LV_PCT(100));
    lv_obj_set_height(sg, LV_SIZE_CONTENT);
    lv_spangroup_set_mode(sg, LV_SPAN_MODE_BREAK);
    lv_obj_set_style_text_font(sg, ui_mono ? ui_mono : F_SM, 0);
    lv_style_t *dflt = ui_color_style(TAIL_TEXT);
    cJSON *line;
    cJSON_ArrayForEach(line, cJSON_GetObjectItem(v, "runs")) {
        cJSON *r;
        cJSON_ArrayForEach(r, line) {
            const char *txt = cJSON_GetStringValue(cJSON_GetArrayItem(r, 0));
            const char *hex = cJSON_GetStringValue(cJSON_GetArrayItem(r, 1));
            if (!txt) continue;
            lv_span_t *sp = lv_spangroup_add_span(sg);
            lv_span_set_text(sp, txt);
            lv_spangroup_set_span_style(sg, sp, hex && *hex ? ui_color_style(strtoul(hex, NULL, 16)) : dflt);
        }
        lv_span_t *nl = lv_spangroup_add_span(sg);
        lv_span_set_text_static(nl, "\n");
        lv_spangroup_set_span_style(sg, nl, dflt);
    }
    lv_spangroup_refresh(sg);
    lv_obj_update_layout(box);
    lv_obj_scroll_to_y(box, tail_follow ? LV_COORD_MAX : tail_y, LV_ANIM_OFF);
    tail_box = box;
}

static void show_view(cJSON *v)
{
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(v, "title"));
    const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(v, "status"));
    const char *q = cJSON_GetStringValue(cJSON_GetObjectItem(v, "q"));
    cJSON *opts = cJSON_GetObjectItem(v, "opts");

    lv_obj_t *back = lv_button_create(ui_body);
    lv_obj_set_size(back, LV_PCT(100), 36);
    lv_obj_set_style_bg_color(back, lv_color_hex(COL_CARD), 0);
    lv_obj_set_style_radius(back, 10, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bt = ui_sized_label(back, "", COL_TEXT, F_MD);
    lv_label_set_text_fmt(bt, LV_SYMBOL_LEFT "  %s", title ? title : "");
    lv_label_set_long_mode(bt, LV_LABEL_LONG_DOT);
    lv_obj_set_width(bt, SCR_W - 150);
    lv_obj_align(bt, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *sl = ui_sized_label(back, st ? st : "", st ? ui_status_color(st) : COL_DIM, F_MD);
    lv_obj_align(sl, LV_ALIGN_RIGHT_MID, 0, 0);

    int n = 0;
    bool multi = false;
    cJSON *o;
    cJSON_ArrayForEach(o, opts) {
        const char *lab = cJSON_GetStringValue(cJSON_GetArrayItem(o, 1));
        if (lab && lab[0] == '[' && lab[2] == ']') multi = true;
        n++;
    }

    if (n) {
        if (q && *q) {
            lv_obj_t *ql = ui_sized_label(ui_body, q, COL_TEXT, F_MD);
            lv_label_set_long_mode(ql, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(ql, LV_PCT(100));
        }
        cJSON_ArrayForEach(o, opts) {
            const char *k = cJSON_GetStringValue(cJSON_GetArrayItem(o, 0));
            const char *lab = cJSON_GetStringValue(cJSON_GetArrayItem(o, 1));
            if (k && lab && k[0] >= '1' && k[0] <= '9') option_card(k, lab, multi);
        }
    } else {
        show_tail(v);
    }
    set_actions(multi, n > 0);
}

// ---------- render ----------

void ui_set_view_mode(bool on)
{
    lv_obj_set_height(ui_body, SCR_H - HDR_H - FOOT_H - (on ? ACT_H : 0));
    if (on) lv_obj_set_hidden(ui_actbar, false);
    else lv_obj_set_hidden(ui_actbar, true);
}

void ui_agents_render(void)
{
    cJSON *agents = cJSON_GetObjectItem(ui_cur, "agents");
    cJSON *view = cJSON_GetObjectItem(ui_cur, "view");
    const char *err = cJSON_GetStringValue(cJSON_GetObjectItem(ui_cur, "error"));
    const char *vid = cJSON_IsObject(view) ? cJSON_GetStringValue(cJSON_GetObjectItem(view, "id")) : NULL;

    tail_remember();
    lv_obj_clean(ui_body);
    lv_obj_scroll_to_y(ui_body, 0, LV_ANIM_OFF);
    bool in_view = watch_id[0] && vid && !strcmp(watch_id, vid);
    ui_set_view_mode(watch_id[0] != 0);
    if (in_view) show_view(view);
    else if (watch_id[0]) ui_label(ui_body, "loading...", COL_DIM);
    else if (err) ui_label(ui_body, err, COL_RED);
    else if (!cJSON_GetArraySize(agents)) ui_label(ui_body, "No agents", COL_DIM);
    else show_agents(agents);
}
