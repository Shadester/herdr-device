// App-level API between the files in main/.
#pragma once
#include <stdbool.h>

void supervisor_start(void);                // Wi-Fi, pairing and the bridge session, forever
void supervisor_forget(bool wifi_too);      // from the UI: forget the Mac (and Wi-Fi) and start over
void debug_http_register(const char *footer_text);  // adds the debug endpoints (once); footer = IP and token
