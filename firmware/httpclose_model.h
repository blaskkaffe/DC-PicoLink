/*
 * When the box's web server closes a connection after its answer (esp32 web.c).
 *
 * ESP-IDF's server (5.4.1) ignores "Connection: close" and keeps every connection open until the
 * client closes it or a newer connection pushes it out. The Dreamcast's programs speak HTTP/1.0
 * and read until the box closes: dccheck's page over the serial line got its FIN 26 s after the
 * last byte (field log 2026-12-13, 0.5.0.5: 4 sockets instead of 2 made the push-out come later).
 *
 * conn: the request's Connection header, NULL when it has none. from_dc: the request came from
 * the Dreamcast. Close when the client asks for it; a Dreamcast request without the header too
 * (HTTP/1.0: no header means close); keep-alive is kept. Browsers (HTTP/1.1, no header) stay open.
 */
#ifndef HTTPCLOSE_MODEL_H
#define HTTPCLOSE_MODEL_H
#include <stdbool.h>
#include <stddef.h>

static inline bool hc_has_token(const char *s, const char *tok) {
    for (; *s; s++) {
        size_t i = 0;
        while (tok[i]) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            if (c != tok[i]) break;
            i++;
        }
        if (!tok[i]) return true;
    }
    return false;
}
static inline bool http_close_after(const char *conn, bool from_dc) {
    if (conn) {
        if (hc_has_token(conn, "close")) return true;
        if (hc_has_token(conn, "keep-alive")) return false;
    }
    return from_dc;
}
#endif
