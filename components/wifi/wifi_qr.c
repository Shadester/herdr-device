#include "wifi.h"

#include <string.h>

// Standard Wi-Fi QR: WIFI:T:WPA;S:<ssid>;P:<pass>;;  with \ ; , : " escaped by a backslash.
bool wifi_qr_parse(const char *qr, wifi_creds_t *w)
{
    memset(w, 0, sizeof(*w));
    if (strncmp(qr, "WIFI:", 5)) return false;
    const char *p = qr + 5;
    while (*p) {
        if (*p == ';') {  // empty field, e.g. the closing ";;"
            p++;
            continue;
        }
        char key = *p;
        if (p[1] != ':') return false;
        p += 2;
        char val[72];
        size_t n = 0;
        while (*p && *p != ';') {
            if (*p == '\\' && p[1]) p++;
            if (n < sizeof(val) - 1) val[n++] = *p;
            p++;
        }
        val[n] = 0;
        if (*p == ';') p++;
        if (key == 'S') {
            if (n >= sizeof(w->ssid)) return false;
            strcpy(w->ssid, val);
        } else if (key == 'P') {
            if (n >= sizeof(w->pass)) return false;
            strcpy(w->pass, val);
        }
    }
    return w->ssid[0] != 0;
}
