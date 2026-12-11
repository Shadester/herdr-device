// Host tests for main/ui_logic.c: cc -Imain test/test_ui_logic.c main/ui_logic.c && ./a.out
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ui_logic.h"

static void test_status_and_level(void)
{
    assert(ui_status_parse("blocked") == UI_ST_BLOCKED);
    assert(ui_status_parse("working") == UI_ST_WORKING);
    assert(ui_status_parse("done") == UI_ST_DONE);
    assert(ui_status_parse("idle") == UI_ST_IDLE);
    assert(ui_status_parse("whatever") == UI_ST_IDLE);
    assert(ui_level(0) == UI_LVL_OK && ui_level(69) == UI_LVL_OK);
    assert(ui_level(70) == UI_LVL_WARN && ui_level(89) == UI_LVL_WARN);
    assert(ui_level(90) == UI_LVL_CRIT && ui_level(100) == UI_LVL_CRIT);
}

static void test_opt_parse(void)
{
    ui_opt_t o;
    ui_opt_parse("Yes", &o);
    assert(!o.box && !o.checked && !strcmp(o.title, "Yes") && !o.desc);
    ui_opt_parse("[x] Pick me\nthe reason", &o);
    assert(o.box && o.checked && !strcmp(o.title, "Pick me") && !strcmp(o.desc, "the reason"));
    ui_opt_parse("[ ] Not me", &o);
    assert(o.box && !o.checked && !strcmp(o.title, "Not me"));
    ui_opt_parse("[X]tight", &o);  // no space after the box
    assert(o.box && o.checked && !strcmp(o.title, "tight"));
    ui_opt_parse("[", &o);  // truncated: not a box, no overread
    assert(!o.box && !strcmp(o.title, "["));
    ui_opt_parse("", &o);
    assert(!o.box && !o.title[0] && !o.desc);
    char longt[300];
    memset(longt, 'a', sizeof(longt) - 1);
    longt[sizeof(longt) - 1] = 0;
    ui_opt_parse(longt, &o);  // title is cut, not overflowed
    assert(strlen(o.title) == sizeof(o.title) - 1);
}

static void test_age(void)
{
    ui_age_t a;
    memset(&a, 0, sizeof(a));
    ui_age_begin(&a);
    ui_age_blocked(&a, "p1", 1000);
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "p1", 1000 + 59999) == 0);
    assert(ui_age_minutes(&a, "p1", 1000 + 60000) == 1);
    assert(ui_age_minutes(&a, "p1", 1000 + 150000) == 2);
    assert(ui_age_minutes(&a, "nope", 5000000) == 0);
    ui_age_begin(&a);  // still blocked: the clock keeps running
    ui_age_blocked(&a, "p1", 1000 + 120000);
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "p1", 1000 + 120000) == 2);
    ui_age_begin(&a);  // no longer blocked: forgotten
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "p1", 1000 + 120000) == 0);
    ui_age_begin(&a);  // blocked again: the clock restarts
    ui_age_blocked(&a, "p1", 900000);
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "p1", 900000) == 0);
    // tick counter wraps
    ui_age_begin(&a);
    ui_age_blocked(&a, "w", 0xFFFFFFFFu - 30000);
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "w", 60000 - 30001) == 1);
    // table full: extra agents are ignored, not corrupting
    memset(&a, 0, sizeof(a));
    ui_age_begin(&a);
    char id[8];
    for (int i = 0; i < UI_MAX_AGENTS + 3; i++) {
        snprintf(id, sizeof(id), "p%d", i);
        ui_age_blocked(&a, id, 0);
    }
    ui_age_end(&a);
    assert(ui_age_minutes(&a, "p11", 120000) == 2 && ui_age_minutes(&a, "p12", 120000) == 0);
}

static ui_sound_t sound_step(ui_chime_t *c, const char *id, const char *st)
{
    ui_chime_begin(c);
    ui_sound_t r = ui_chime_update(c, id, st);
    ui_chime_end(c);
    return r;
}

static bool step(ui_chime_t *c, const char *id, const char *st)  // true = the done chime
{
    return sound_step(c, id, st) == UI_SOUND_DONE;
}

static void test_chime(void)
{
    ui_chime_t c;
    memset(&c, 0, sizeof(c));
    assert(!step(&c, "a", "done"));      // first sight: never
    assert(!step(&c, "a", "done"));
    assert(!step(&c, "a", "working"));
    assert(step(&c, "a", "done"));       // working -> done
    assert(!step(&c, "a", "done"));      // only once
    assert(!step(&c, "a", "working"));
    assert(!step(&c, "a", "blocked"));
    assert(!step(&c, "a", "done"));      // blocked -> done is not "finished working"
    // closed agents free their slot, so a new agent can still chime
    memset(&c, 0, sizeof(c));
    char id[8];
    for (int i = 0; i < 3 * UI_MAX_AGENTS; i++) {
        snprintf(id, sizeof(id), "n%d", i);
        assert(!step(&c, id, "working"));  // each agent appears and goes away (slot freed by end())
    }
    assert(!step(&c, "late", "working"));
    assert(step(&c, "late", "done"));
    // waiting: any status -> blocked sounds the alert once; first sight and staying blocked do not
    memset(&c, 0, sizeof(c));
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_NONE);  // already waiting when first seen
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_NONE);
    assert(sound_step(&c, "b", "working") == UI_SOUND_NONE);
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_WAIT);  // working -> blocked
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_NONE);  // only once
    assert(sound_step(&c, "b", "idle") == UI_SOUND_NONE);
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_WAIT);  // idle -> blocked
    assert(sound_step(&c, "b", "done") == UI_SOUND_NONE);     // done after waiting: no chime, no alert
    assert(sound_step(&c, "b", "blocked") == UI_SOUND_WAIT);
}

static void test_backlight(void)
{
    // (mac_asleep, ms since last line, touched, wake_left, must_stay_on)
    assert(ui_backlight_on(false, 500, false, 0, false));    // Mac awake
    assert(!ui_backlight_on(true, 500, false, 0, false));    // Mac asleep, nothing else
    assert(ui_backlight_on(true, 500, true, 0, false));      // touched
    assert(ui_backlight_on(true, 500, false, 1, false));     // woken by a blocked agent
    assert(!ui_backlight_on(true, 500, false, -5, false));   // wake expired
    assert(!ui_backlight_on(true, 20000, false, 0, false));  // display was off, link drops: the Mac is asleep, stay off
    assert(ui_backlight_on(true, 20000, true, 0, false));    // ... until touched
    assert(ui_backlight_on(false, 20000, false, 0, false));  // display was on, link drops: show the problem
    assert(ui_backlight_on(false, 60000, false, 0, false));
    assert(!ui_backlight_on(false, 130000, false, 0, false)); // down for minutes: off, Mac awake or not
    assert(!ui_backlight_on(true, 3600000, false, 0, false)); // overnight
    assert(ui_backlight_on(false, 3600000, true, 0, false));  // a touch wakes it
    assert(ui_backlight_on(false, 3600000, false, 0, true));  // pairing screen never turns off
    assert(ui_backlight_on(true, 3600000, false, 0, true));
}

static void test_hash(void)
{
    uint32_t a = ui_hash(ui_hash(ui_hash_init(), "ab"), "c");
    uint32_t b = ui_hash(ui_hash_init(), "abc");
    assert(a == b);  // feeding in pieces equals one string
    assert(b != ui_hash(ui_hash_init(), "abd"));
    assert(ui_hash_init() == 2166136261u && ui_hash(ui_hash_init(), "a") == 0xe40c292cu);  // FNV-1a("a")
}

static int orient_feed(ui_orient_t *o, int n, int x, int y, int z)
{
    int r = -1;
    while (n--) {
        int v = ui_orient_step(o, x, y, z);
        if (v >= 0) r = v;
    }
    return r;
}

static void test_orient(void)
{
    ui_orient_t o = {0};
    assert(orient_feed(&o, 2, 16000, 0, 0) == -1);       // two polls are not enough
    assert(orient_feed(&o, 1, 16000, 0, 0) == 1);        // the third switches (+x down)
    assert(orient_feed(&o, 5, 16000, 0, 0) == -1);       // already there
    assert(orient_feed(&o, 3, 0, 0, 16384) == -1);       // flat keeps it
    assert(orient_feed(&o, 3, 1500, -900, -16300) == -1);  // nearly flat too
    assert(orient_feed(&o, 3, 9123, -954, -14645) == -1);  // reclined, still +x: already there
    assert(orient_feed(&o, 3, -16000, 0, 0) == 3);       // -x down
    assert(orient_feed(&o, 3, 0, 16000, 0) == 0);        // +y down is the base
    assert(orient_feed(&o, 3, 0, -16000, 0) == 2);       // -y down: turned over
    // near 45 degrees nothing moves; a flicker never reaches three in a row
    assert(orient_feed(&o, 10, 11800, 11800, 0) == -1);
    ui_orient_t f = {0};
    for (int i = 0; i < 20; i++) assert(ui_orient_step(&f, i % 2 ? 16000 : 0, i % 2 ? 0 : 16000, 0) == -1);
}

int main(void)
{
    test_status_and_level();
    test_opt_parse();
    test_age();
    test_chime();
    test_backlight();
    test_hash();
    test_orient();
    puts("ui_logic: ok");
    return 0;
}
