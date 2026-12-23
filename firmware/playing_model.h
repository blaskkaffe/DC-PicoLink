/*
 * Which game the Dreamcast runs, as openMenu's Serial VMU tells it (host-compilable): it writes
 * OPENMENU/LASTDISC.TXT ("<serial>-<slot>") when it starts a game and removes it after the backup, when
 * the console is back in openMenu. A console switched off in the middle leaves the file, so after "off"
 * the file counts again only when the card was written since (a new start writes it).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

typedef struct { char serial[16]; int slot; bool off; uint32_t off_writes; } play_t;

static inline bool play_parse(const char *b, size_t n, char serial[16], int *slot) {
    while (n && (b[n - 1] == '\n' || b[n - 1] == '\r' || b[n - 1] == ' ')) n--;
    *slot = 1; serial[0] = 0;
    if (n > 2 && b[n - 2] == '-' && b[n - 1] >= '1' && b[n - 1] <= '5') { *slot = b[n - 1] - '0'; n -= 2; }
    if (!n || n >= 16) return false;
    for (size_t i = 0; i < n; i++) {
        char c = b[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) { serial[0] = 0; return false; }
        serial[i] = c;
    }
    serial[n] = 0;
    return true;
}
/* the console is off: whatever is in the file is over; writes: the card's write count now */
static inline void play_off(play_t *p, uint32_t writes) {
    if (!p->off) { p->off = true; p->off_writes = writes; }
    p->serial[0] = 0;
}
/* the file as read now (n 0: not there); true: a game runs (p->serial, p->slot) */
static inline bool play_file(play_t *p, const char *b, size_t n, uint32_t writes) {
    if (p->off && writes == p->off_writes) return false;
    p->off = false;
    return play_parse(b, n, p->serial, &p->slot);
}
/* "SLOT1.VMU" .. "SLOT5.VMU": a Serial VMU image */
static inline bool play_is_slot(const char *name) {
    return strlen(name) == 9 && !strncasecmp(name, "SLOT", 4) && name[4] >= '1' && name[4] <= '5' && !strcasecmp(name + 5, ".VMU");
}
/* a title for the page: printable ASCII without quotes, one line */
static inline void play_title(char *o, size_t cap, const char *b, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap && b[i] != '\r' && b[i] != '\n' && b[i]; i++) o[k++] = b[i] < 32 || b[i] > 126 || b[i] == '"' || b[i] == '\\' ? ' ' : b[i];
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
}
