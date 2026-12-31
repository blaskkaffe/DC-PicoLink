/* the parts of esp32/main/app.h dcnet.c uses (host test) */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef size_t (*dcnet_out_t)(const void *data, size_t len);
typedef void (*dcnet_done_t)(void);
typedef bool (*dcnet_eth_out_t)(const uint8_t *f, size_t n);
void dcnet_start(void); int dcnet_mode(void); void dcnet_set_mode(int m); bool dcnet_selected(void); bool dcnet_star69(void);
void dcnet_select(bool dcnet, const char *who); void dcnet_set_star69(bool on);
bool dcnet_call(const char *number, dcnet_out_t out, dcnet_done_t done); void dcnet_from_dc(const uint8_t *p, size_t n);
void dcnet_hangup(void); bool dcnet_active(void); size_t dcnet_info_json(char *out, size_t cap);
void dcnet_eth_port(int iface, dcnet_eth_out_t out); bool dcnet_eth_frame(int iface, const uint8_t *f, size_t n, const uint8_t mac[6]);
void dcnet_eth_gone(int iface); bool dcnet_eth_on(int iface); uint32_t dcnet_eth_ip(void); void dcnet_try(unsigned seconds);
void say_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
bool tcp_ok_here(const char *who); void *ext_alloc(size_t n);
bool dc_eth_is_active(void); bool wired_dc_active(void);
#define task_ext(fn, name, st, arg, prio, h) xTaskCreate(fn, name, st, arg, prio, h)
#if !defined(__GLIBC__) || __GLIBC__ < 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ < 38)
static inline size_t strlcpy(char *d, const char *s, size_t n) { size_t l = strlen(s); if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy(d, s, c); d[c] = 0; } return l; }
#endif
