int ppp_init(void); int ppp_scif_init(int bps); int ppp_modem_init(const char *number, int blind, int *conn_rate); int ppp_set_login(const char *u, const char *p); int ppp_connect(void); int ppp_shutdown(void);
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
typedef struct ppp_device {
    const char *name; const char *descr; int index; uint32_t flags; void *privdata;
    int (*detect)(struct ppp_device *self); int (*init)(struct ppp_device *self); int (*shutdown)(struct ppp_device *self);
    int (*tx)(struct ppp_device *self, const uint8_t *data, size_t len, uint32_t flags);
    const uint8_t *(*rx)(struct ppp_device *self, ssize_t *out_len);
} ppp_device_t;
int ppp_set_device(ppp_device_t *dev);
