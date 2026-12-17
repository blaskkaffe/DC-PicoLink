#include <stdint.h>
#include <stddef.h>
#include <sys/queue.h>
typedef struct netif { LIST_ENTRY(netif) if_list; const char *name; uint32_t flags; uint8_t ip_addr[4], gateway[4], dns[4]; } netif_t;
LIST_HEAD(netif_list, netif);
extern struct netif_list net_if_list;
#define NETIF_REGISTERED 0x00000001
int net_unreg_device(netif_t *device);
extern netif_t *net_default_dev;
typedef void (*net_echo_cb)(const uint8_t *ip, uint16_t seq, uint64_t delta_us, uint8_t ttl, const uint8_t *data, size_t len);
extern net_echo_cb net_icmp_echo_cb;
int net_icmp_send_echo(netif_t *net, const uint8_t ipaddr[4], uint16_t ident, uint16_t seq, const uint8_t *data, size_t size);
int net_init(uint32_t ip);
void net_shutdown(void);
netif_t *net_set_default(netif_t *n);
