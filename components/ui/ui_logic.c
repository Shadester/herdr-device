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

bool ui_chime_update(ui_chime_t *c, const char *id, const char *status)
{
    int slot = find(c->s[0].id, sizeof(c->s[0]), id);
    if (slot < 0) {
        for (int i = 0; i < UI_MAX_AGENTS && slot < 0; i++)
            if (!c->s[i].id[0]) slot = i;
        if (slot < 0) return false;
        snprintf(c->s[slot].id, UI_ID_LEN, "%s", id);
        c->s[slot].working = false;
    }
    c->s[slot].seen = true;
    bool chime = c->s[slot].working && !strcmp(status, "done");
    c->s[slot].working = !strcmp(status, "working");
    return chime;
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
    if (since_line_ms > UI_STALE_MS) return true;          // link just dropped: show the problem
    return !mac_asleep;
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
