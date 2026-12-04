// LAN HTTP service (port 8080): firmware push plus endpoints other modules add. See http_service.c.
#pragma once
#include <stdbool.h>

#include "esp_http_server.h"

// Start the server (once; later calls only return the token). on_status gets "updating firmware" and
// "update failed" while an OTA runs. Returns the device token, to show on the footer.
const char *http_service_start(void (*on_status)(const char *text));
void http_service_add(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *));
// true if the request carries the token; otherwise sends 401 and returns false.
bool http_service_auth(httpd_req_t *r);
// Keep the running OTA image (cancels the rollback). Safe from any task.
void http_service_mark_valid(void);
