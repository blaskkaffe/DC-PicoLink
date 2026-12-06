/*
 * netbridge - PPP server for the Dreamcast on top of lwIP, plus NAT to the
 * upstream interface (Wi-Fi). Transport-agnostic: bytes to and from the
 * Dreamcast go through two plain functions, so the same file can sit behind
 * the UART link (Option B) or call the modem FIFOs directly (Option A, once
 * ported from pppapi to the lwIP raw API for NO_SYS builds).
 */
#ifndef DCM_NETBRIDGE_H
#define DCM_NETBRIDGE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef void (*nb_send_fn)(void *user, const uint8_t *p, size_t n);   /* bytes towards the Dreamcast */

typedef struct {
    const char *local_ip;      /* our end of the PPP link, e.g. "192.168.167.1" */
    const char *remote_ip;     /* address given to the Dreamcast, e.g. "192.168.167.2" */
    const char *dns;           /* DNS handed to the Dreamcast; NULL/"" = upstream DNS */
    const char *dns2;          /* secondary DNS; NULL/"" = none */
    const char *pap_user;      /* non-NULL: require PAP with exactly this user name ... */
    const char *pap_password;  /* ... and password (lwIP cannot accept "anything") */
    nb_send_fn send;
    void *user;
} nb_config_t;

void nb_init(const nb_config_t *cfg);
void nb_call_connected(void);                 /* modem reported CONNECT: start answering PPP */
void nb_call_ended(void);                     /* NO CARRIER / on-hook: tear PPP down */
void nb_input(const uint8_t *p, size_t n);    /* bytes from the Dreamcast */
bool nb_ppp_up(void);

#endif
