// herdr status panel. Bridge lines (see bridge/herdr_device.py) drive everything.
//
// Screens: agent list (blocked first, red, with how long they have waited) and, after a tap, one
// agent's screen: the prompt's question, tappable option cards and a fixed action bar.
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

#include "board.h"
#include "herdr.h"

// Palettes (GitHub dark / light inspired) and fonts. The bridge reports the Mac's appearance; the
// device follows it (set_theme rebuilds the screen). Tail boxes stay dark in both: ANSI colours assume it.
typedef struct { uint32_t bg, card, line, text, dim, blue, green, red, amber, red_bg; } theme_t;
static const theme_t T_DARK = {0x0d1117, 0x161b22, 0x2b323b, 0xe6edf3, 0x8b949e, 0x2f81f7, 0x3fb950, 0xf85149, 0xd29922, 0x2d1618};
static const theme_t T_LIGHT = {0xf6f8fa, 0xffffff, 0xd0d7de, 0x1f2328, 0x656d76, 0x0969da, 0x1a7f37, 0xcf222e, 0x9a6700, 0xffebe9};
static const theme_t *th = &T_DARK;
#define COL_BG (th->bg)
#define COL_CARD (th->card)
#define COL_LINE (th->line)
#define COL_TEXT (th->text)
#define COL_DIM (th->dim)
#define COL_BLUE (th->blue)
#define COL_GREEN (th->green)
#define COL_RED (th->red)
#define COL_AMBER (th->amber)
#define COL_RED_BG (th->red_bg)
#define TAIL_BG 0x010409
#define TAIL_TEXT 0xe6edf3
#define F_SM (&lv_font_montserrat_12)
#define F_MD (&lv_font_montserrat_14)
#define F_LG (&lv_font_montserrat_16)

#define MAX_ROWS 8
#define SCR_W LCD_H_RES
#define SCR_H LCD_V_RES
#define HDR_H 44
#define FOOT_H 22
#define ACT_H 52

extern const uint8_t mono_ttf_start[] asm("_binary_JetBrainsMono_Regular_ttf_start");
extern const uint8_t mono_ttf_end[] asm("_binary_JetBrainsMono_Regular_ttf_end");
static lv_font_t *mono;  // JetBrains Mono, rendered at runtime by LVGL's TinyTTF

#define MAX_CSTYLE 16
static struct { uint32_t rgb; bool used; lv_style_t st; } cst[MAX_CSTYLE];  // one style per tail colour

static lv_style_t *color_style(uint32_t rgb)
{
    int free_slot = -1;
    for (int i = 0; i < MAX_CSTYLE; i++) {
        if (cst[i].used && cst[i].rgb == rgb) return &cst[i].st;
        if (!cst[i].used && free_slot < 0) free_slot = i;
    }
    int i = free_slot >= 0 ? free_slot : 0;  // table full: reuse the first (rare, palette is small)
    if (cst[i].used) lv_style_reset(&cst[i].st);
    cst[i].used = true;
    cst[i].rgb = rgb;
    lv_style_init(&cst[i].st);
    lv_style_set_text_color(&cst[i].st, lv_color_hex(rgb));
    lv_style_set_text_font(&cst[i].st, mono ? mono : F_SM);
    return &cst[i].st;
}

static lv_obj_t *scr, *alert_bar, *conn_dot, *conn_lbl, *wait_pill, *wait_lbl;
// One usage meter: dim name, coloured percent (by level), dim reset time, bar below.
typedef struct { lv_obj_t *name, *pct, *rst, *bar; } meter_t;
static meter_t m5, m7;
static lv_obj_t *body, *actbar;
static lv_obj_t *hint_lbl, *info_lbl, *scan_lbl;
static char conn_text[32] = "starting", info_text[64];  // kept so a theme rebuild can restore them
static lv_obj_t *cam;  // pairing preview canvas, NULL when not pairing
static uint16_t *cam_buf;
static uint32_t sig_h;       // hash of the last rendered content; skip rebuild when unchanged
static bool sig_ok;
static char watch_id[16];    // agent whose screen is open ("" = list)
static lv_obj_t *tail_box;
static int32_t tail_y;
static bool tail_follow = true;
static char row_ids[MAX_ROWS][16];
static cJSON *cur;           // last bridge line, re-rendered on local UI changes
static bool more_keys;       // action bar shows the raw key row

// How long each agent has been blocked (ticks at first sight), for "waiting 2m".
static struct { char id[16]; TickType_t since; } blk[MAX_ROWS];

static uint32_t status_color(const char *s)
{
    if (!strcmp(s, "blocked")) return COL_RED;
    if (!strcmp(s, "working")) return COL_BLUE;
    if (!strcmp(s, "done")) return COL_GREEN;
    return COL_DIM;  // idle, unknown
}

static uint32_t level_color(int pct)
{
    return pct >= 90 ? COL_RED : pct >= 70 ? COL_AMBER : COL_GREEN;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, F_MD, 0);
    return l;
}

static lv_obj_t *sized_label(lv_obj_t *parent, const char *text, uint32_t color, const lv_font_t *f)
{
    lv_obj_t *l = label(parent, text, color);
    lv_obj_set_style_text_font(l, f, 0);
    return l;
}

static lv_obj_t *plain(lv_obj_t *parent)  // transparent, borderless, non-scrolling container
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *card(lv_obj_t *parent, uint32_t bg, uint32_t border)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_width(c, LV_PCT(100));
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(c, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_pad_all(c, 10, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static void sync_age(cJSON *agents)  // update blk[] from the agents line; returns via blk
{
    bool seen[MAX_ROWS] = {0};
    cJSON *a;
    cJSON_ArrayForEach(a, agents) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(a, "status"));
        if (!id || !st || strcmp(st, "blocked")) continue;
        int slot = -1, free_slot = -1;
        for (int i = 0; i < MAX_ROWS; i++) {
            if (blk[i].id[0] && !strcmp(blk[i].id, id)) slot = i;
            if (!blk[i].id[0] && free_slot < 0) free_slot = i;
        }
        if (slot < 0 && free_slot >= 0) {
            slot = free_slot;
            strlcpy(blk[slot].id, id, sizeof(blk[slot].id));
            blk[slot].since = xTaskGetTickCount();
        }
        if (slot >= 0) seen[slot] = true;
    }
    for (int i = 0; i < MAX_ROWS; i++)
        if (!seen[i]) blk[i].id[0] = 0;
}

static int waited_min(const char *id)
{
    for (int i = 0; i < MAX_ROWS; i++)
        if (blk[i].id[0] && !strcmp(blk[i].id, id)) return (xTaskGetTickCount() - blk[i].since) / pdMS_TO_TICKS(60000);
    return 0;
}

// ---------- events ----------

static void rerender(void *arg);

static void on_key(lv_event_t *e)
{
    const char *key = lv_event_get_user_data(e);
    herdr_net_send_key(watch_id, key);
    lv_obj_t *btn = lv_event_get_target(e);
    lv_obj_add_state(btn, LV_STATE_DISABLED);  // one tap per prompt state; a fresh line rebuilds
    sig_ok = false;
}

static void on_row(lv_event_t *e)
{
    const char *id = row_ids[(intptr_t)lv_event_get_user_data(e)];
    strlcpy(watch_id, id, sizeof(watch_id));
    tail_follow = true;
    more_keys = false;
    herdr_net_send_key(id, "watch");
    sig_ok = false;
    lv_async_call(rerender, NULL);
}

static void on_back(lv_event_t *e)
{
    watch_id[0] = 0;
    more_keys = false;
    herdr_net_send_key("", "watch");
    sig_ok = false;
    lv_async_call(rerender, NULL);
}

static void on_more(lv_event_t *e)
{
    more_keys = !more_keys;
    sig_ok = false;
    lv_async_call(rerender, NULL);
}

// Long-press on the status text opens a small chooser (child of scr, so a theme rebuild removes it).
static lv_obj_t *forget_dlg;
static lv_obj_t *button(lv_obj_t *parent, const char *text, uint32_t bg, uint32_t fg, int grow, const char *key, lv_event_cb_t cb);

static void on_forget(lv_event_t *e)
{
    int what = (int)(intptr_t)lv_event_get_user_data(e);  // 0 cancel, 1 pairing, 2 Wi-Fi and pairing
    lv_obj_delete_async(forget_dlg);
    forget_dlg = NULL;
    if (what) herdr_net_unpair(what == 2);
}

static void on_unpair(lv_event_t *e)
{
    if (forget_dlg) return;
    forget_dlg = lv_obj_create(scr);
    lv_obj_set_size(forget_dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_radius(forget_dlg, 0, 0);
    lv_obj_set_style_border_width(forget_dlg, 0, 0);
    lv_obj_set_style_bg_color(forget_dlg, lv_color_hex(COL_BG), 0);
    lv_obj_set_flex_flow(forget_dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(forget_dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(forget_dlg, 10, 0);
    lv_obj_set_style_pad_hor(forget_dlg, 60, 0);
    lv_obj_remove_flag(forget_dlg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *t = sized_label(forget_dlg, "Forget", COL_TEXT, F_LG);
    lv_obj_set_style_pad_bottom(t, 4, 0);
    static const struct { const char *text; int what; } opt[] = {
        {"Pairing only", 1}, {"Wi-Fi and pairing", 2}, {"Cancel", 0}};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = button(forget_dlg, opt[i].text, i == 1 ? COL_RED_BG : COL_CARD, i == 1 ? COL_RED : COL_TEXT, 0,
                             NULL, on_forget);
        lv_obj_set_width(b, LV_PCT(100));
        lv_obj_remove_event_cb(b, on_forget);  // button() passes a key string; use our int instead
        lv_obj_add_event_cb(b, on_forget, LV_EVENT_CLICKED, (void *)(intptr_t)opt[i].what);
    }
}

// ---------- widgets ----------

static lv_obj_t *button(lv_obj_t *parent, const char *text, uint32_t bg, uint32_t fg, int grow, const char *key, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 44);
    lv_obj_set_flex_grow(b, grow);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_LINE), LV_STATE_DISABLED);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = sized_label(b, text, fg, F_LG);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)key);
    return b;
}

// Action bar contents depend on the prompt kind; "More" swaps in the raw keys.
static void set_actions(bool multi, bool has_opts)
{
    lv_obj_clean(actbar);
    if (more_keys) {
        button(actbar, LV_SYMBOL_LEFT, COL_CARD, COL_TEXT, 1, "left", on_key);
        button(actbar, LV_SYMBOL_RIGHT, COL_CARD, COL_TEXT, 1, "right", on_key);
        button(actbar, LV_SYMBOL_UP, COL_CARD, COL_TEXT, 1, "up", on_key);
        button(actbar, LV_SYMBOL_DOWN, COL_CARD, COL_TEXT, 1, "down", on_key);
        button(actbar, LV_SYMBOL_NEW_LINE, COL_GREEN, 0xffffff, 1, "enter", on_key);
        button(actbar, LV_SYMBOL_KEYBOARD, COL_LINE, COL_TEXT, 1, "more", on_more);
        return;
    }
    button(actbar, LV_SYMBOL_CLOSE " Esc", COL_RED_BG, COL_RED, 1, "esc", on_key);
    if (multi) button(actbar, "Next " LV_SYMBOL_RIGHT, COL_BLUE, 0xffffff, 2, "right", on_key);
    else if (!has_opts) button(actbar, "Enter " LV_SYMBOL_NEW_LINE, COL_GREEN, 0xffffff, 2, "enter", on_key);
    button(actbar, LV_SYMBOL_KEYBOARD, COL_LINE, COL_TEXT, has_opts && !multi ? 2 : 1, "more", on_more);
}

static void show_agents(cJSON *agents)
{
    int idx = 0;
    // Blocked agents first: they are why you are looking at this.
    for (int pass = 0; pass < 2; pass++) {
        cJSON *a;
        cJSON_ArrayForEach(a, agents) {
            if (idx >= MAX_ROWS) return;
            const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(a, "title"));
            const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(a, "status"));
            const char *rid = cJSON_GetStringValue(cJSON_GetObjectItem(a, "id"));
            if (!title || !st || !rid) continue;
            bool blocked = !strcmp(st, "blocked");
            if (blocked != (pass == 0)) continue;
            strlcpy(row_ids[idx], rid, sizeof(row_ids[idx]));

            lv_obj_t *row = card(body, blocked ? COL_RED_BG : COL_CARD, blocked ? COL_RED : COL_LINE);
            lv_obj_set_height(row, 62);
            lv_obj_add_event_cb(row, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
            idx++;

            lv_obj_t *dot = lv_obj_create(row);
            lv_obj_set_size(dot, 10, 10);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            lv_obj_set_style_bg_color(dot, lv_color_hex(status_color(st)), 0);
            lv_obj_align(dot, LV_ALIGN_LEFT_MID, 0, 0);

            lv_obj_t *t = sized_label(row, title, COL_TEXT, F_LG);
            lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
            lv_obj_set_width(t, SCR_W - 160);
            cJSON *ctx = cJSON_GetObjectItem(a, "ctx"), *cp = cJSON_GetObjectItem(a, "ctx_pct");
            bool two_lines = cJSON_IsNumber(ctx);
            lv_obj_align(t, LV_ALIGN_LEFT_MID, 22, two_lines ? -10 : 0);
            if (two_lines) {  // second line: context tokens and fill
                lv_obj_t *line = plain(row);
                lv_obj_set_size(line, SCR_W - 160, 16);
                lv_obj_align(line, LV_ALIGN_LEFT_MID, 22, 12);
                lv_obj_set_flex_flow(line, LV_FLEX_FLOW_ROW);
                lv_obj_set_style_pad_column(line, 8, 0);
                lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
                if (cJSON_IsNumber(ctx)) {
                    char tk[24];
                    snprintf(tk, sizeof(tk), "%dk", (int)(ctx->valuedouble / 1000));
                    sized_label(line, tk, COL_DIM, F_SM);
                    char pc[8];
                    snprintf(pc, sizeof(pc), "%d%%", cJSON_IsNumber(cp) ? cp->valueint : 0);
                    sized_label(line, pc, level_color(cJSON_IsNumber(cp) ? cp->valueint : 0), F_SM);
                }
            }

            char sub[24];
            int m = blocked ? waited_min(rid) : 0;
            if (blocked && m > 0) snprintf(sub, sizeof(sub), "waiting %dm", m);
            else snprintf(sub, sizeof(sub), "%s", blocked ? "waiting" : st);
            lv_obj_t *chip = sized_label(row, sub, status_color(st), F_MD);
            lv_obj_align(chip, LV_ALIGN_RIGHT_MID, 0, 0);
        }
    }
}

// One option card: number/checkbox badge, bold label, dim description. Tapping sends its digit.
static void option_card(const char *key, const char *text, bool multi)
{
    static const char *digits[] = {"", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    bool box = text[0] == '[' && text[2] == ']';
    bool checked = box && (text[1] == 'x' || text[1] == 'X');
    if (box) text += text[3] == ' ' ? 4 : 3;
    char title[96];
    const char *nl = strchr(text, '\n');
    size_t tl = nl ? (size_t)(nl - text) : strlen(text);
    snprintf(title, sizeof(title), "%.*s", (int)tl, text);
    const char *desc = nl ? nl + 1 : NULL;

    uint32_t accent = COL_LINE, fill = COL_CARD;
    if (!multi && !strncmp(title, "Yes", 3)) accent = COL_GREEN;
    else if (!multi && !strncmp(title, "No", 2)) accent = COL_RED;
    else if (!multi) accent = COL_BLUE;
    if (checked) accent = COL_GREEN;

    lv_obj_t *c = card(body, fill, accent);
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
    lv_obj_set_style_bg_color(badge, lv_color_hex(checked ? COL_GREEN : COL_LINE), 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bl = sized_label(badge, checked ? LV_SYMBOL_OK : key, 0xffffff, F_MD);
    lv_obj_center(bl);

    lv_obj_t *col = plain(c);
    lv_obj_set_width(col, SCR_W - 90);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *tt = sized_label(col, title, COL_TEXT, F_MD);
    lv_label_set_long_mode(tt, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(tt, LV_PCT(100));
    if (desc && *desc) {
        lv_obj_t *dl = sized_label(col, desc, COL_DIM, F_SM);
        lv_label_set_long_mode(dl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(dl, LV_PCT(100));
    }
}

// The tail box is rebuilt on every change (the thinking counter ticks each second). Keep the reader's
// scroll position: only follow the newest line when they were already at the bottom.

static void tail_remember(void)
{
    if (tail_box && lv_obj_is_valid(tail_box)) {
        tail_y = lv_obj_get_scroll_y(tail_box);
        tail_follow = lv_obj_get_scroll_bottom(tail_box) <= 8;
    }
    tail_box = NULL;
}

static void show_view(cJSON *v)
{
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(v, "title"));
    const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(v, "status"));
    const char *q = cJSON_GetStringValue(cJSON_GetObjectItem(v, "q"));
    cJSON *opts = cJSON_GetObjectItem(v, "opts");

    lv_obj_t *back = lv_button_create(body);
    lv_obj_set_size(back, LV_PCT(100), 36);
    lv_obj_set_style_bg_color(back, lv_color_hex(COL_CARD), 0);
    lv_obj_set_style_radius(back, 10, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bt = sized_label(back, "", COL_TEXT, F_MD);
    lv_label_set_text_fmt(bt, LV_SYMBOL_LEFT "  %s", title ? title : "");
    lv_label_set_long_mode(bt, LV_LABEL_LONG_DOT);
    lv_obj_set_width(bt, SCR_W - 150);
    lv_obj_align(bt, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *sl = sized_label(back, st ? st : "", st ? status_color(st) : COL_DIM, F_MD);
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
            lv_obj_t *ql = sized_label(body, q, COL_TEXT, F_MD);
            lv_label_set_long_mode(ql, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(ql, LV_PCT(100));
        }
        cJSON_ArrayForEach(o, opts) {
            const char *k = cJSON_GetStringValue(cJSON_GetArrayItem(o, 0));
            const char *lab = cJSON_GetStringValue(cJSON_GetArrayItem(o, 1));
            if (k && lab && k[0] >= '1' && k[0] <= '9') option_card(k, lab, multi);
        }
    } else {  // no options: the screen tail like a terminal, in colour and monospace
        lv_obj_t *box = card(body, TAIL_BG, COL_LINE);
        lv_obj_set_height(box, SCR_H - HDR_H - FOOT_H - ACT_H - 16 - 8 - 36);
        lv_obj_add_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_pad_all(box, 8, 0);
        cJSON *runs = cJSON_GetObjectItem(v, "runs");
        lv_obj_t *sg = lv_spangroup_create(box);
        lv_obj_set_width(sg, LV_PCT(100));
        lv_obj_set_height(sg, LV_SIZE_CONTENT);
        lv_spangroup_set_mode(sg, LV_SPAN_MODE_BREAK);
        lv_obj_set_style_text_font(sg, mono ? mono : F_SM, 0);
        lv_style_t *dflt = color_style(TAIL_TEXT);
        cJSON *line;
        cJSON_ArrayForEach(line, runs) {
            cJSON *r;
            cJSON_ArrayForEach(r, line) {
                const char *txt = cJSON_GetStringValue(cJSON_GetArrayItem(r, 0));
                const char *hex = cJSON_GetStringValue(cJSON_GetArrayItem(r, 1));
                if (!txt) continue;
                lv_span_t *sp = lv_spangroup_add_span(sg);
                lv_span_set_text(sp, txt);
                lv_spangroup_set_span_style(sg, sp, hex && *hex ? color_style(strtoul(hex, NULL, 16)) : dflt);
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
    set_actions(multi, n > 0);
}

// ---------- render ----------

static void set_view_mode(bool on)
{
    lv_obj_set_height(body, SCR_H - HDR_H - FOOT_H - (on ? ACT_H : 0));
    if (on) lv_obj_remove_flag(actbar, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(actbar, LV_OBJ_FLAG_HIDDEN);
}

static void render(void)
{
    cJSON *agents = cJSON_GetObjectItem(cur, "agents");
    cJSON *view = cJSON_GetObjectItem(cur, "view");
    const char *err = cJSON_GetStringValue(cJSON_GetObjectItem(cur, "error"));
    const char *vid = cJSON_IsObject(view) ? cJSON_GetStringValue(cJSON_GetObjectItem(view, "id")) : NULL;

    tail_remember();
    lv_obj_clean(body);
    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
    bool in_view = watch_id[0] && vid && !strcmp(watch_id, vid);
    set_view_mode(watch_id[0] != 0);
    if (in_view) show_view(view);
    else if (watch_id[0]) label(body, "loading...", COL_DIM);
    else if (err) label(body, err, COL_RED);
    else if (!cJSON_GetArraySize(agents)) label(body, "No agents", COL_DIM);
    else show_agents(agents);
}

static void rerender(void *arg)  // lv_async_call: runs in the LVGL task, lock held
{
    if (cur) render();
}

static void pulse_cb(void *obj, int32_t v)
{
    lv_obj_set_style_bg_opa(obj, v, 0);
}

static void set_waiting(int n)
{
    if (n) {
        lv_label_set_text_fmt(wait_lbl, "%d waiting", n);
        lv_obj_remove_flag(wait_pill, LV_OBJ_FLAG_HIDDEN);
        if (lv_obj_has_flag(alert_bar, LV_OBJ_FLAG_HIDDEN)) {  // new alert: start the pulse
            lv_obj_remove_flag(alert_bar, LV_OBJ_FLAG_HIDDEN);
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
        lv_obj_add_flag(alert_bar, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(wait_pill, LV_OBJ_FLAG_HIDDEN);
    }
}

// Screen follows the Mac: the bridge reports when the Mac's display is asleep. A touch or a newly
// blocked agent lights it for WAKE_MS. No fresh line (offline) = stay on, so problems stay visible.
#define WAKE_MS 30000
static atomic_bool mac_asleep;  // written by the ssh task, read by the LVGL timer
static _Atomic uint32_t last_line_ms, wake_until_ms;

static void backlight_timer(lv_timer_t *t)
{
    (void)t;
    uint32_t now = lv_tick_get();
    bool stale = now - last_line_ms > 15000;
    bool touched = lv_display_get_inactive_time(NULL) < WAKE_MS;
    bool on = !mac_asleep || stale || touched || (int32_t)(wake_until_ms - now) > 0;
    static int last = -1;
    if (on != last) herdr_backlight(on);
    last = on;
}

static void set_meter(meter_t *m, int pct, const char *reset)
{
    if (pct < 0) {
        lv_label_set_text(m->pct, "--");
        lv_obj_set_style_text_color(m->pct, lv_color_hex(COL_DIM), 0);
        lv_label_set_text(m->rst, "");
        lv_bar_set_value(m->bar, 0, LV_ANIM_OFF);
        return;
    }
    uint32_t c = level_color(pct);
    lv_label_set_text_fmt(m->pct, "%d%%", pct);
    lv_obj_set_style_text_color(m->pct, lv_color_hex(c), 0);
    if (reset && *reset) lv_label_set_text_fmt(m->rst, LV_SYMBOL_REFRESH "  %s", reset);
    else lv_label_set_text(m->rst, "");
    lv_bar_set_value(m->bar, pct, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(m->bar, lv_color_hex(c), LV_PART_INDICATOR);
}

static void build_screen(void);

// Switch palette and rebuild the whole screen (only while not pairing: the camera preview lives in body).
#define BRIGHT_DARK 100   // backlight %, tune by eye
#define BRIGHT_LIGHT 60

static void set_theme(bool dark)
{
    if (cam || dark == (th == &T_DARK)) return;
    th = dark ? &T_DARK : &T_LIGHT;
    herdr_brightness(dark ? BRIGHT_DARK : BRIGHT_LIGHT);
    lv_obj_clean(scr);  // also stops the alert pulse (its target is deleted)
    hint_lbl = scan_lbl = NULL;
    build_screen();
    lv_label_set_text(conn_lbl, conn_text);
    lv_obj_set_style_bg_color(conn_dot, lv_color_hex(!strcmp(conn_text, "live") ? COL_GREEN : COL_RED), 0);
    lv_label_set_text(info_lbl, info_text);
    sig_ok = false;  // body re-renders with the new colours
}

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
    sync_age(agents);
    int waiting = 0, age_sum = 0;
    cJSON *ag;
    cJSON_ArrayForEach(ag, agents) {
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "status"));
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "id"));
        if (st && id && !strcmp(st, "blocked")) {
            waiting++;
            age_sum += waited_min(id);
        }
    }
    set_waiting(waiting);
    // A chime when an agent goes from working to done. First sight of an agent never chimes.
    static struct { char id[16]; bool working; } seen_st[MAX_ROWS];
    cJSON_ArrayForEach(ag, agents) {
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "status"));
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "id"));
        if (!st || !id) continue;
        int slot = -1, free_slot = -1;
        for (int i = 0; i < MAX_ROWS; i++) {
            if (!strcmp(seen_st[i].id, id)) slot = i;
            else if (!seen_st[i].id[0] && free_slot < 0) free_slot = i;
        }
        if (slot < 0 && free_slot >= 0) {
            slot = free_slot;
            strlcpy(seen_st[slot].id, id, sizeof(seen_st[slot].id));
        }
        if (slot < 0) continue;
        if (seen_st[slot].working && !strcmp(st, "done")) beep_done();
        seen_st[slot].working = !strcmp(st, "working");
    }
    static int prev_waiting;
    if (waiting > prev_waiting) wake_until_ms = lv_tick_get() + WAKE_MS;
    prev_waiting = waiting;
    cJSON *asleep = cJSON_GetObjectItem(root, "asleep");
    mac_asleep = cJSON_IsBool(asleep) && cJSON_IsTrue(asleep);
    last_line_ms = lv_tick_get();

    if (cJSON_IsObject(usage)) {
        cJSON *h5 = cJSON_GetObjectItem(usage, "h5"), *d7 = cJSON_GetObjectItem(usage, "d7");
        set_meter(&m5, h5 ? h5->valueint : -1, cJSON_GetStringValue(cJSON_GetObjectItem(usage, "h5_reset")));
        set_meter(&m7, d7 ? d7->valueint : -1, cJSON_GetStringValue(cJSON_GetObjectItem(usage, "d7_reset")));
    } else {
        set_meter(&m5, -1, NULL);
        set_meter(&m7, -1, NULL);
    }

    if (watch_id[0]) {  // keep the bridge in step with the open screen
        bool present = false;
        cJSON_ArrayForEach(ag, agents) {
            const char *aid = cJSON_GetStringValue(cJSON_GetObjectItem(ag, "id"));
            if (aid && !strcmp(aid, watch_id)) present = true;
        }
        if (!present) {  // agent closed
            watch_id[0] = 0;
            sig_ok = false;
        } else if (!cJSON_IsObject(view)) {  // bridge restarted: ask again
            herdr_net_send_key(watch_id, "watch");
        }
    }

    uint32_t h = 2166136261u;  // FNV-1a over everything that changes the screen
    char *a = cJSON_PrintUnformatted(agents);
    char *b = cJSON_PrintUnformatted(view);
    char tail[40];
    snprintf(tail, sizeof(tail), "|%d|%s|%d", age_sum, watch_id, more_keys);
    const char *parts[] = {a ? a : "", b ? b : "", err ? err : "", tail};
    for (int i = 0; i < 4; i++)
        for (const unsigned char *c = (const unsigned char *)parts[i]; *c; c++) h = (h ^ *c) * 16777619u;
    cJSON_free(a);
    cJSON_free(b);

    cJSON_Delete(cur);
    cur = root;
    if (!sig_ok || h != sig_h) {
        sig_h = h;
        sig_ok = true;
        render();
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
        if (!live && !cam) {  // stale agents must not look current
            sig_ok = false;
            watch_id[0] = 0;
            cJSON_Delete(cur);
            cur = NULL;
            set_waiting(0);
            set_view_mode(false);
            lv_obj_clean(body);
        }
    }
    lvgl_port_unlock();
}

void herdr_ui_pairing(const char *hint)
{
    if (!lvgl_port_lock(0)) return;
    if (hint && !cam) {
        sig_ok = false;
        watch_id[0] = 0;
        set_view_mode(false);
        lv_obj_clean(body);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_t *box = plain(body);
        lv_obj_set_size(box, 240, 180);
        if (!cam_buf) cam_buf = heap_caps_malloc(160 * 120 * 2, MALLOC_CAP_SPIRAM);
        cam = lv_canvas_create(box);
        lv_canvas_set_buffer(cam, cam_buf, 160, 120, LV_COLOR_FORMAT_RGB565);
        lv_image_set_pivot(cam, 0, 0);
        lv_image_set_scale(cam, 384);  // 160 px * 384/256 = 240 px
        lv_obj_t *col = plain(body);
        lv_obj_set_size(col, SCR_W - 240 - 16 - 8, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col, 8, 0);
        hint_lbl = label(col, hint, COL_DIM);
        lv_label_set_long_mode(hint_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(hint_lbl, LV_PCT(100));
        scan_lbl = label(col, "", COL_AMBER);
        lv_label_set_long_mode(scan_lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(scan_lbl, LV_PCT(100));
    } else if (hint && cam) {
        lv_label_set_text(hint_lbl, hint);
    } else if (!hint && cam) {
        cam = NULL;
        scan_lbl = NULL;
        sig_ok = false;
        lv_obj_clean(body);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    }
    lvgl_port_unlock();
}

void herdr_ui_scan_status(const char *text)
{
    if (!lvgl_port_lock(50)) return;  // never hold up the camera loop
    if (scan_lbl) lv_label_set_text(scan_lbl, text);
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

void herdr_ui_preview(const uint8_t *gray, int w, int h)
{
    if (!cam_buf || w != 160 || h != 120) return;
    if (!lvgl_port_lock(100)) {  // never block the scanner on the UI
        static unsigned skipped;
        if (skipped++ % 20 == 0) ESP_LOGW("ui", "preview: LVGL lock busy (%u skipped)", skipped);
        return;
    }
    if (cam) {
        for (int i = 0; i < w * h; i++) {
            uint8_t g = gray[i];
            cam_buf[i] = ((g >> 3) << 11) | ((g >> 2) << 5) | (g >> 3);
        }
        lv_obj_invalidate(cam);
    }
    lvgl_port_unlock();
}

static lv_obj_t *meter_bar(lv_obj_t *parent, int x)
{
    lv_obj_t *b = lv_bar_create(parent);
    lv_obj_set_size(b, 120, 6);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, x, 30);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_GREEN), LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, 3, 0);
    lv_obj_set_style_radius(b, 3, LV_PART_INDICATOR);
    return b;
}

static void make_meter(meter_t *m, const char *name, int x)
{
    lv_obj_t *row = plain(scr);
    lv_obj_set_size(row, LV_SIZE_CONTENT, 24);  // grows with the reset text, no clipping
    lv_obj_align(row, LV_ALIGN_TOP_LEFT, x, 3);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(row, 5, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    m->name = sized_label(row, name, COL_DIM, F_SM);
    m->pct = sized_label(row, "--", COL_DIM, F_LG);
    m->rst = sized_label(row, "", COL_DIM, F_SM);
    m->bar = meter_bar(scr, x);
}

static void build_screen(void)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    conn_dot = lv_obj_create(scr);
    lv_obj_set_size(conn_dot, 8, 8);
    lv_obj_set_style_radius(conn_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(conn_dot, 0, 0);
    lv_obj_set_style_bg_color(conn_dot, lv_color_hex(COL_RED), 0);
    lv_obj_align(conn_dot, LV_ALIGN_TOP_LEFT, 12, 17);
    conn_lbl = sized_label(scr, "starting", COL_DIM, F_MD);
    lv_obj_align(conn_lbl, LV_ALIGN_TOP_LEFT, 28, 12);
    lv_obj_t *hit = lv_obj_create(scr);  // long-press the status text to unpair
    lv_obj_set_size(hit, 140, 40);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hit, 0, 0);
    lv_obj_align(hit, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_event_cb(hit, on_unpair, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_move_background(hit);

    wait_pill = lv_obj_create(scr);
    lv_obj_set_size(wait_pill, LV_SIZE_CONTENT, 20);
    lv_obj_set_style_bg_color(wait_pill, lv_color_hex(COL_RED), 0);
    lv_obj_set_style_radius(wait_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(wait_pill, 0, 0);
    lv_obj_set_style_pad_hor(wait_pill, 10, 0);
    lv_obj_set_style_pad_ver(wait_pill, 0, 0);
    lv_obj_remove_flag(wait_pill, LV_OBJ_FLAG_SCROLLABLE);
    wait_lbl = sized_label(wait_pill, "", 0xffffff, F_MD);
    lv_obj_center(wait_lbl);
    lv_obj_align(wait_pill, LV_ALIGN_BOTTOM_RIGHT, -6, -1);  // footer: the header row is full
    lv_obj_add_flag(wait_pill, LV_OBJ_FLAG_HIDDEN);

    make_meter(&m5, "5h", 150);
    make_meter(&m7, "7d", 290);

    alert_bar = lv_obj_create(scr);  // pulses red while anything is waiting
    lv_obj_set_size(alert_bar, SCR_W, 4);
    lv_obj_set_style_bg_color(alert_bar, lv_color_hex(COL_RED), 0);
    lv_obj_set_style_border_width(alert_bar, 0, 0);
    lv_obj_set_style_radius(alert_bar, 0, 0);
    lv_obj_align(alert_bar, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(alert_bar, LV_OBJ_FLAG_HIDDEN);

    info_lbl = sized_label(scr, "", COL_DIM, F_SM);
    lv_obj_align(info_lbl, LV_ALIGN_BOTTOM_MID, 0, -4);

    body = lv_obj_create(scr);
    lv_obj_set_size(body, SCR_W, SCR_H - HDR_H - FOOT_H);
    lv_obj_align(body, LV_ALIGN_TOP_LEFT, 0, HDR_H);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_pad_all(body, 8, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(body, 8, 0);

    actbar = lv_obj_create(scr);  // fixed above the footer while an agent's screen is open
    lv_obj_set_size(actbar, SCR_W, ACT_H);
    lv_obj_align(actbar, LV_ALIGN_BOTTOM_MID, 0, -FOOT_H);
    lv_obj_set_style_bg_color(actbar, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_border_width(actbar, 0, 0);
    lv_obj_set_style_radius(actbar, 0, 0);
    lv_obj_set_style_pad_all(actbar, 8, 0);
    lv_obj_remove_flag(actbar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(actbar, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(actbar, 8, 0);
    lv_obj_add_flag(actbar, LV_OBJ_FLAG_HIDDEN);
}

void herdr_ui_start(void)
{
    scr = lv_screen_active();
    last_line_ms = lv_tick_get();
    lv_timer_create(backlight_timer, 500, NULL);
    mono = lv_tiny_ttf_create_data_ex(mono_ttf_start, mono_ttf_end - mono_ttf_start, 12, LV_FONT_KERNING_NONE, 256);
    build_screen();
}

// Debug: snapshot of the active screen as RGB565 in PSRAM (LVGL's own 64 KB pool is too small).
// Caller frees with heap_caps_free.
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
