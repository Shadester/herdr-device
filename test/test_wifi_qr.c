// Host tests for components/wifi/wifi_qr.c
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "wifi.h"

int main(void)
{
    wifi_creds_t w;
    assert(wifi_qr_parse("WIFI:T:WPA;S:home;P:secret;;", &w) && !strcmp(w.ssid, "home") && !strcmp(w.pass, "secret"));
    assert(wifi_qr_parse("WIFI:S:open net;;", &w) && !strcmp(w.ssid, "open net") && !w.pass[0]);  // no password
    assert(wifi_qr_parse("WIFI:T:WPA;P:pw;S:late;;", &w) && !strcmp(w.ssid, "late"));              // any order
    assert(wifi_qr_parse("WIFI:S:a\\;b;P:p\\:q\\\\r;;", &w) && !strcmp(w.ssid, "a;b") && !strcmp(w.pass, "p:q\\r"));  // escapes
    assert(!wifi_qr_parse("HERDR-PAIR:2:abc", &w));   // the pairing QR is not a Wi-Fi QR
    assert(!wifi_qr_parse("WIFI:T:WPA;P:pw;;", &w));  // no SSID
    assert(!wifi_qr_parse("WIFI:S", &w));             // malformed
    char longssid[100] = "WIFI:S:";
    memset(longssid + 7, 'x', 40);
    strcpy(longssid + 47, ";;");
    assert(!wifi_qr_parse(longssid, &w));             // SSID longer than 32 bytes
    puts("wifi_qr: ok");
    return 0;
}
