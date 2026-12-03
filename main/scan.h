#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "driver/i2c_master.h"

// Give the scanner the shared I2C bus (AXP2101 power + camera SCCB).
void scan_init(i2c_master_bus_handle_t bus);
// Power the camera and block until a "HERDR-PAIR:" or "WIFI:" QR code is read. Camera is off on return.
// Returns false if the camera could not start.
bool scan_code(char *out, size_t cap);

const uint8_t *scan_debug_frame(int *w, int *h);  // last captured frame (may be NULL)
bool scan_inject(const char *code);  // finish a running scan_code with a HERDR-PAIR: code from the network
int scan_audio_power(void);  // AXP2101 ALDO1-4 on (audio rails); returns the LDO register before, -1 on failure
