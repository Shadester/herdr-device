// Camera QR scanner (OV5640 grayscale, quirc). Knows nothing about the UI: preview frames and aiming
// hints go to an observer set by the app.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*preview)(const uint8_t *gray, int w, int h);  // 160x120 frame, called from the scan loop
    void (*status)(const char *aim_hint);                // aiming hint text, every few frames
} scan_observer_t;
void scan_set_observer(const scan_observer_t *o);

// Power the camera and block until a "HERDR-PAIR:" or "WIFI:" QR code is read. Camera is off on return.
// Returns false if the camera could not start.
bool scan_code(char *out, size_t cap);

const uint8_t *scan_debug_frame(int *w, int *h);  // last captured frame (may be NULL)
bool scan_inject(const char *code);  // finish a running scan_code with a HERDR-PAIR: code from the network
