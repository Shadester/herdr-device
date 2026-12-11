#include "ui_logic.h"

#include <stdio.h>
#include <string.h>

ui_status_t ui_status_parse(const char *s)
{
    if (!strcmp(s, "blocked")) return UI_ST_BLOCKED;
    if (!strcmp(s, "working")) return UI_ST_WORKING;
    if (!strcmp(s, "done")) return UI_ST_DONE;
    return UI_ST_IDLE;
}

ui_level_t ui_level(int pct)
{
    return pct >= 90 ? UI_LVL_CRIT : pct >= 70 ? UI_LVL_WARN : UI_LVL_OK;
}

void ui_opt_parse(const char *text, ui_opt_t *o)
{
    o->box = text[0] == '[' && text[1] && text[2] == ']';
    o->checked = o->box && (text[1] == 'x' || text[1] == 'X');
    if (o->box) text += text[3] == ' ' ? 4 : 3;
    const char *nl = strchr(text, '\n');
    size_t tl = nl ? (size_t)(nl - text) : strlen(text);
    snprintf(o->title, sizeof(o->title), "%.*s", (int)tl, text);
    o->desc = nl ? nl + 1 : NULL;
}

// Slot holding id, or -1. The slots are structs; stride is the struct size, first is the first id field.
static int find(const char *first, size_t stride, const char *id)
{
    for (int i = 0; i < UI_MAX_AGENTS; i++) {
        const char *s = first + i * stride;
        if (*s && !strcmp(s, id)) return i;
    }
    return -1;
}

void ui_age_begin(ui_age_t *a)
{
    for (int i = 0; i < UI_MAX_AGENTS; i++) a->s[i].seen = false;
}

void ui_age_blocked(ui_age_t *a, const char *id, uint32_t now_ms)
{
    int slot = find(a->s[0].id, sizeof(a->s[0]), id);
    if (slot < 0) {
        for (int i = 0; i < UI_MAX_AGENTS && slot < 0; i++)
            if (!a->s[i].id[0]) slot = i;
        if (slot < 0) return;  // table full
        snprintf(a->s[slot].id, UI_ID_LEN, "%s", id);
        a->s[slot].since_ms = now_ms;
    }
    a->s[slot].seen = true;
}

void ui_age_end(ui_age_t *a)
{
    for (int i = 0; i < UI_MAX_AGENTS; i++)
        if (!a->s[i].seen) a->s[i].id[0] = 0;
}

int ui_age_minutes(const ui_age_t *a, const char *id, uint32_t now_ms)
{
    int slot = find(a->s[0].id, sizeof(a->s[0]), id);
    return slot < 0 ? 0 : (int)((now_ms - a->s[slot].since_ms) / 60000);
}

void ui_chime_begin(ui_chime_t *c)
{
    for (int i = 0; i < UI_MAX_AGENTS; i++) c->s[i].seen = false;
}

ui_sound_t ui_chime_update(ui_chime_t *c, const char *id, const char *status)
{
    bool blocked_now = !strcmp(status, "blocked");
    int slot = find(c->s[0].id, sizeof(c->s[0]), id);
    if (slot < 0) {
        for (int i = 0; i < UI_MAX_AGENTS && slot < 0; i++)
            if (!c->s[i].id[0]) slot = i;
        if (slot < 0) return UI_SOUND_NONE;
        snprintf(c->s[slot].id, UI_ID_LEN, "%s", id);
        c->s[slot].working = false;
        c->s[slot].blocked = blocked_now;  // first sight: already waiting is not news
    }
    c->s[slot].seen = true;
    ui_sound_t sound = UI_SOUND_NONE;
    if (c->s[slot].working && !strcmp(status, "done")) sound = UI_SOUND_DONE;
    else if (blocked_now && !c->s[slot].blocked) sound = UI_SOUND_WAIT;
    c->s[slot].working = !strcmp(status, "working");
    c->s[slot].blocked = blocked_now;
    return sound;
}

void ui_chime_end(ui_chime_t *c)
{
    for (int i = 0; i < UI_MAX_AGENTS; i++)
        if (!c->s[i].seen) c->s[i].id[0] = 0;
}

bool ui_backlight_on(bool mac_asleep, uint32_t since_line_ms, bool touched, int32_t wake_left_ms, bool must_stay_on)
{
    if (must_stay_on || touched || wake_left_ms > 0) return true;
    if (since_line_ms > UI_OFFLINE_SHOW_MS) return false;  // link down for a while: Mac asleep or gone
    return !mac_asleep;  // the last line said the Mac's display was off: a link that drops now is the Mac sleeping, not a problem
}

// Which gravity direction means which rotation: +x, -x, +y, -y. A calibration knob: set from /stats accel
// readings with the device held in each orientation.
static const int ORIENT_OF[4] = {1, 3, 0, 2};

int ui_orient_step(ui_orient_t *s, int ax, int ay, int az)
{
    int axx = ax < 0 ? -ax : ax, ayy = ay < 0 ? -ay : ay, azz = az < 0 ? -az : az;
    int big = axx > ayy ? axx : ayy, small = axx > ayy ? ayy : axx;
    int want = -1;
    (void)azz;  // a reclined device (z large) still has a clear in-plane direction; flat has none
    if (big > 4915 && big - small > 2000)  // 0.3 g in the screen plane, 0.12 g ahead of the other axis
        want = ORIENT_OF[axx > ayy ? (ax > 0 ? 0 : 1) : (ay > 0 ? 2 : 3)];
    if (want < 0 || want == s->cur) {
        s->count = 0;
        return -1;
    }
    if (want != s->cand) {
        s->cand = want;
        s->count = 0;
    }
    if (++s->count < UI_ORIENT_HOLD) return -1;
    s->count = 0;
    s->cur = want;
    return want;
}

uint32_t ui_hash_init(void)
{
    return 2166136261u;
}

uint32_t ui_hash(uint32_t h, const char *s)
{
    for (const unsigned char *c = (const unsigned char *)s; *c; c++) h = (h ^ *c) * 16777619u;
    return h;
}
