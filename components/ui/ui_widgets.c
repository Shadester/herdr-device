#include <string.h>

#include "ui_common.h"
#include "ui_logic.h"

extern const uint8_t mono_ttf_start[] asm("_binary_JetBrainsMono_Regular_ttf_start");
extern const uint8_t mono_ttf_end[] asm("_binary_JetBrainsMono_Regular_ttf_end");
lv_font_t *ui_mono;

void ui_widgets_init(void)
{
    ui_mono = lv_tiny_ttf_create_data_ex(mono_ttf_start, mono_ttf_end - mono_ttf_start, 12, LV_FONT_KERNING_NONE, 256);
}

#define MAX_CSTYLE 16
static struct { uint32_t rgb; bool used; lv_style_t st; } cst[MAX_CSTYLE];  // one style per tail colour

lv_style_t *ui_color_style(uint32_t rgb)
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
    lv_style_set_text_font(&cst[i].st, ui_mono ? ui_mono : F_SM);
    return &cst[i].st;
}

uint32_t ui_status_color(const char *s)
{
    switch (ui_status_parse(s)) {
    case UI_ST_BLOCKED: return COL_RED;
    case UI_ST_WORKING: return COL_BLUE;
    case UI_ST_DONE: return COL_GREEN;
    default: return COL_DIM;
    }
}

uint32_t ui_level_color(int pct)
{
    switch (ui_level(pct)) {
    case UI_LVL_CRIT: return COL_RED;
    case UI_LVL_WARN: return COL_AMBER;
    default: return COL_GREEN;
    }
}

lv_obj_t *ui_label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(l, F_MD, 0);
    return l;
}

lv_obj_t *ui_sized_label(lv_obj_t *parent, const char *text, uint32_t color, const lv_font_t *f)
{
    lv_obj_t *l = ui_label(parent, text, color);
    lv_obj_set_style_text_font(l, f, 0);
    return l;
}

lv_obj_t *ui_plain(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

lv_obj_t *ui_card(lv_obj_t *parent, uint32_t bg, uint32_t border)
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

// user is handed to cb through lv_event_get_user_data (a key string, or an int cast to a pointer).
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, uint32_t bg, uint32_t fg, int grow, const void *user, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 44);
    lv_obj_set_flex_grow(b, grow);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COL_LINE), LV_STATE_DISABLED);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = ui_sized_label(b, text, fg, F_LG);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, (void *)user);
    return b;
}
