// UI decisions with no LVGL or FreeRTOS in them, so they can be tested on the host (test/run.sh).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_MAX_AGENTS 12  // rows on the list; local agents plus those on saved machines
#define UI_ID_LEN 16

typedef enum { UI_ST_IDLE, UI_ST_WORKING, UI_ST_BLOCKED, UI_ST_DONE } ui_status_t;
ui_status_t ui_status_parse(const char *s);  // unknown = idle

typedef enum { UI_LVL_OK, UI_LVL_WARN, UI_LVL_CRIT } ui_level_t;
ui_level_t ui_level(int pct);  // usage and context fill: >= 70 warn, >= 90 crit

// One option line from the bridge: "[x] Title\ndescription" (multi-select) or "Title\ndescription".
typedef struct {
    bool box, checked;
    char title[96];
    const char *desc;  // points into the input, NULL if none
} ui_opt_t;
void ui_opt_parse(const char *text, ui_opt_t *o);

// How long each agent has been blocked. Per bridge line: begin, blocked() per blocked agent, end.
typedef struct {
    struct { char id[UI_ID_LEN]; uint32_t since_ms; bool seen; } s[UI_MAX_AGENTS];
} ui_age_t;
void ui_age_begin(ui_age_t *a);
void ui_age_blocked(ui_age_t *a, const char *id, uint32_t now_ms);
void ui_age_end(ui_age_t *a);  // forgets agents that were not blocked this time
int ui_age_minutes(const ui_age_t *a, const char *id, uint32_t now_ms);

// Sounds: a chime when an agent goes working -> done, an alert when an agent starts waiting (any status ->
// blocked). First sight of an agent never sounds. Per bridge line: begin, update() per agent, end.
typedef struct {
    struct { char id[UI_ID_LEN]; bool working, blocked, seen; } s[UI_MAX_AGENTS];
} ui_chime_t;
typedef enum { UI_SOUND_NONE, UI_SOUND_DONE, UI_SOUND_WAIT } ui_sound_t;
void ui_chime_begin(ui_chime_t *c);
ui_sound_t ui_chime_update(ui_chime_t *c, const char *id, const char *status);
void ui_chime_end(ui_chime_t *c);  // forgets closed agents, so their slots are reusable

// Screen follows the Mac's display. wake_left_ms > 0: a touch or new blocked agent woke it recently.
// No line from the bridge: the link is down. If the last line said the Mac's display was off, the Mac is
// asleep and the screen stays off. Otherwise show the problem for UI_OFFLINE_SHOW_MS (a real problem stays
// visible), then turn off. A touch or a screen that must stay up (pairing, Wi-Fi setup) overrides.
#define UI_OFFLINE_SHOW_MS 120000
bool ui_backlight_on(bool mac_asleep, uint32_t since_line_ms, bool touched, int32_t wake_left_ms, bool must_stay_on);

// Screen rotation from gravity (raw accelerometer, 16384 per g). A new orientation needs the gravity
// direction in the screen plane clearly along one axis (> 0.3 g, 0.12 g ahead of the other, so a tilt near 45
// degrees never flaps) for UI_ORIENT_HOLD polls in a row. Lying flat (no in-plane gravity) keeps the current
// one. A reclined device (z large) still counts. Zeroed state = rotation 0.
#define UI_ORIENT_HOLD 3
typedef struct { int cur, cand, count; } ui_orient_t;
int ui_orient_step(ui_orient_t *s, int ax, int ay, int az);  // new rotation 0..3, or -1 = unchanged

uint32_t ui_hash_init(void);
uint32_t ui_hash(uint32_t h, const char *s);  // FNV-1a, feed several strings in turn
