// Shared by the UI files: palette, fonts, widget helpers and the few pieces of state the screens share.
//   herdr_ui.c   frame (header, meters, footer), theme, backlight, bridge line handling
//   ui_agents.c  agent list, one agent's screen (tail, option cards, action bar)
//   ui_pair.c    pairing screen (camera preview)
//   ui_widgets.c palette-aware widget helpers, tail colour styles
//   ui_logic.c   decisions without LVGL (host tests in test/)
#pragma once
#include <stdbool.h>

#include "cJSON.h"
#include "lvgl.h"

#include "board.h"
#include "ui.h"

// Palettes (GitHub dark / light inspired). The bridge reports the Mac's appearance; the device follows
// it (set_theme rebuilds the screen). Tail boxes stay dark in both: ANSI colours assume it.
typedef struct { uint32_t bg, card, line, text, dim, blue, green, red, amber, red_bg; } theme_t;
extern const theme_t *ui_theme;
#define COL_BG (ui_theme->bg)
#define COL_CARD (ui_theme->card)
#define COL_LINE (ui_theme->line)
#define COL_TEXT (ui_theme->text)
#define COL_DIM (ui_theme->dim)
#define COL_BLUE (ui_theme->blue)
#define COL_GREEN (ui_theme->green)
#define COL_RED (ui_theme->red)
#define COL_AMBER (ui_theme->amber)
#define COL_RED_BG (ui_theme->red_bg)
#define TAIL_BG 0x010409
#define TAIL_TEXT 0xe6edf3
#define F_SM (&lv_font_montserrat_12)
#define F_MD (&lv_font_montserrat_14)
#define F_LG (&lv_font_montserrat_16)

// Screen size follows the rotation (board_set_rotation); a rotation rebuilds the screen, so layouts read these
// when they are built. Portrait is 320x480: the meters move to a second header row.
#define SCR_W (lv_display_get_horizontal_resolution(NULL))
#define SCR_H (lv_display_get_vertical_resolution(NULL))
#define UI_PORTRAIT (SCR_W < SCR_H)
#define HDR_H (UI_PORTRAIT ? 72 : 44)
#define FOOT_H 22
#define ACT_H 52

// ui_widgets.c
extern lv_font_t *ui_mono;  // JetBrains Mono at runtime (TinyTTF); NULL before ui_widgets_init
void ui_widgets_init(void);
lv_style_t *ui_color_style(uint32_t rgb);  // text style per tail colour, cached
uint32_t ui_status_color(const char *status);
uint32_t ui_level_color(int pct);
lv_obj_t *ui_label(lv_obj_t *parent, const char *text, uint32_t color);
lv_obj_t *ui_sized_label(lv_obj_t *parent, const char *text, uint32_t color, const lv_font_t *f);
lv_obj_t *ui_plain(lv_obj_t *parent);  // transparent, borderless, non-scrolling
lv_obj_t *ui_card(lv_obj_t *parent, uint32_t bg, uint32_t border);
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, uint32_t bg, uint32_t fg, int grow, const void *user, lv_event_cb_t cb);

extern ui_hooks_t ui_hooks;  // what the UI may call outside itself; never NULL members after start

// State shared between the screens (defined in herdr_ui.c)
extern lv_obj_t *ui_scr, *ui_body, *ui_actbar;
extern bool ui_sig_ok;  // clear to force the next bridge line to rebuild the body
extern cJSON *ui_cur;   // last bridge line, re-rendered on local UI changes

// ui_agents.c (LVGL lock held for all of these)
void ui_agents_render(void);                      // rebuild the body from ui_cur
void ui_agents_line(cJSON *agents, int *waiting, int *age_sum);  // per bridge line: ages, chime, counts
void ui_agents_keep_watch(cJSON *agents, cJSON *view);  // drop or re-request the open agent's screen
void ui_agents_close(void);                       // leave the agent's screen, hide the action bar
const char *ui_agents_state(void);                // watched id and key mode, for the change hash
void ui_set_view_mode(bool on);
void ui_agents_widgets_gone(void);                // the screen was cleaned: drop pointers into it

// herdr_ui.c
void ui_leave_portrait(void);  // the pairing screens are landscape only: turn the screen before showing one

// ui_pair.c
bool ui_pairing_active(void);
