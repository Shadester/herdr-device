// Session with the bridge on the Mac (see bridge/herdr_device.py and docs/architecture.md).
#pragma once
#include <stdbool.h>

#include "pairing.h"

#define LINK_LINE_MAX 16384  // longest bridge line; pass a buffer this big to link_run

typedef struct {
    void (*on_line)(const char *json);   // one bridge line, from the calling task
    void (*on_status)(const char *text); // "ssh connecting", "live", "offline", or an error text
    void (*on_live)(void);               // the bridge is up and streaming (optional)
} link_hooks_t;

void link_init(const link_hooks_t *hooks);
void link_send_key(const char *id, const char *key);  // queued, dropped if full; key "watch" opens/closes a screen

// Connect, run the bridge and stream lines until the session ends, the bridge goes quiet for 15 s, or
// stop() returns true (polled about 4 times a second). Returns when the session is closed.
void link_run(const pair_cfg_t *cfg, char *line_buf, bool (*stop)(void));
