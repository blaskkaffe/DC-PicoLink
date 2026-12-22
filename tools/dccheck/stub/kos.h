/* Stand-ins for the KallistiOS declarations dccheck uses (signatures copied from KallistiOS at the commit the CI pins): a syntax check without KOS. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stddef.h>
#define KOS_INIT_FLAGS(x) int kos_init_flags_dummy
#define INIT_DEFAULT 0
uint64_t timer_ms_gettime64(void);
void thd_sleep(int ms);
void thd_pass(void); int thd_set_hz(unsigned int hertz); unsigned int thd_get_hz(void);
typedef struct kthread kthread_t; kthread_t *thd_create(int detach, void *(*routine)(void *), void *param); int thd_join(kthread_t *thd, void **value_ptr);
void arch_menu(void) __attribute__((noreturn));
extern uint16_t *vram_s;
#define BFONT_HEIGHT 24
void bfont_draw_str_ex(void *b, uint32_t width, uint32_t fg, uint32_t bg, uint8_t bpp, bool opaque, const char *str);
typedef struct maple_device maple_device_t;
typedef struct { uint32_t buttons; int ltrig, rtrig; } cont_state_t;
#define MAPLE_FUNC_CONTROLLER 1
#define MAPLE_FUNC_LCD 4
maple_device_t *maple_enum_type(int n, uint32_t func);
void *maple_dev_status(maple_device_t *d);
#define CONT_A 4
#define CONT_B 2
#define CONT_X 0x400
#define CONT_Y 0x200
#define CONT_START 8
#define CONT_DPAD_UP 0x10
#define CONT_DPAD_DOWN 0x20
#define CONT_DPAD_LEFT 0x40
#define CONT_DPAD_RIGHT 0x80
typedef uint32_t irq_mask_t;
irq_mask_t irq_disable(void);
void irq_restore(irq_mask_t m);
typedef uint32_t irq_t; typedef struct irq_context irq_context_t;
int irq_set_handler(irq_t code, void (*h)(irq_t, irq_context_t *, void *), void *data);
#define EXC_SCIF_ERI 0x0700
#define EXC_SCIF_RXI 0x0720
#define EXC_SCIF_BRI 0x0740
typedef int file_t;
#define O_DIR 0x1000
file_t fs_open(const char *fn, int mode);
void *fs_readdir(file_t f);
int fs_close(file_t f);
typedef struct kos_blockdev kos_blockdev_t;
struct kos_blockdev { int x; };
void vid_set_mode(int dm, int pm);
void vid_clear(uint8_t r, uint8_t g, uint8_t b);
#define DM_640x480 1
#define PM_RGB565 1
int dbgio_dev_select(const char *name);

typedef struct { uint32_t pkt_sent, pkt_send_failed, pkt_recv, pkt_recv_bad_size, pkt_recv_bad_chksum, pkt_recv_bad_proto; } net_ipv4_stats_t;
static inline net_ipv4_stats_t net_ipv4_get_stats(void) { net_ipv4_stats_t s = {0}; return s; }
typedef struct { uint32_t pkt_sent, pkt_send_failed, pkt_recv, pkt_recv_bad_size, pkt_recv_bad_chksum, pkt_recv_no_sock; } net_udp_stats_t;
static inline net_udp_stats_t net_udp_get_stats(void) { net_udp_stats_t s = {0}; return s; }
