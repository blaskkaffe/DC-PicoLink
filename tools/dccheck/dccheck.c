/*
 * dccheck: a Dreamcast program that tests a DC-PicoLink (cable + ESP32) by itself, with no
 * computer: the ESP32 on the other end is the test partner. Pick a path with the controller;
 * every run does the SD card checks first (when a card answers), then that one network path,
 * then shows a QR code of the results and sends the full report to the box's web page
 * (POST /api/dclog, shown under "Dreamcast test reports", in "Copy log" too). KallistiOS starts
 * its network stack once per boot, so each network path is one run (reset the console between).
 *
 *   A  serial cable: AT commands and the cable following the Dreamcast's rate, then a PPP call
 *   B  W5500 over the cable: DHCP from the ESP32, then the same network checks
 *   X  the Dreamcast's own modem to a USB modem on the ESP32: a PPP call
 *   Y  a broadband adapter on the ESP32's wired port: DHCP, then the network checks
 *   Start  exit
 * Network checks: addresses, ping to the box (3 sizes), DNS (first answer, cached answer, a
 * name that does not exist), the Quake III master server list and ping times of its servers,
 * NTP, HTTP from the box and from the Internet.
 * The report also goes to /sd/DCCHECK.TXT when a card is there (not after the W5500 path: once
 * a program has opened the W5500 socket the cable serves no SD card until the next program).
 */
#include <kos.h>
#include <errno.h>
#include <dc/fs_dcload.h>
#include <dc/scif.h>
#include <dc/sd.h>
#include <dc/flashrom.h>
#include <dc/vmu_fb.h>
#include <dc/net/w5500_adapter.h>
#include <dc/net/broadband_adapter.h>
#include <dc/modem/modem.h>
#include <dc/g2bus.h>
#include <kos/net.h>
#include <ppp/ppp.h>
#include <fat/fs_fat.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <malloc.h>
#include <arch/exec.h>
#include "report.h"
#include "isp.h"

KOS_INIT_FLAGS(INIT_DEFAULT);         /* no INIT_NET: the path chosen decides which adapter starts */

#define DCC_STR2(x) #x
#define DCC_STR(x) DCC_STR2(x)
#ifdef DCC_BUILD_ID
#define DCC_BUILD DCC_STR(DCC_BUILD_ID)
#else
#define DCC_BUILD __DATE__
#endif

static rep_t rep;
static uint64_t ms(void) { return timer_ms_gettime64(); }

/* ---------- screen: a title, a scrolling log, a status line ---------- */
#define COLS 50
#define ROWS 17
#define X0 20
#define Y0 24
static char con[ROWS][COLS + 1];
static uint16_t conc[ROWS];
static char title[COLS + 1];
static void draw_row(int y, uint16_t col, const char *s) {
    char b[COLS + 1]; snprintf(b, sizeof b, "%-*.*s", COLS, COLS, s);
    bfont_draw_str_ex(vram_s + (Y0 + y * BFONT_HEIGHT) * 640 + X0, 640, col, 0x0000, 16, true, b);
}
static void redraw(void) {
    draw_row(0, 0x07FF, title);
    for (int i = 0; i < ROWS; i++) draw_row(i + 1, conc[i], con[i]);
}
static void show(uint16_t col, const char *fmt, ...) {
    char t[160]; va_list a; va_start(a, fmt); vsnprintf(t, sizeof t, fmt, a); va_end(a);
    rep_log(&rep, "%s", t);
    memmove(con[0], con[1], sizeof con[0] * (ROWS - 1)); memmove(conc, conc + 1, sizeof conc[0] * (ROWS - 1));
    snprintf(con[ROWS - 1], COLS + 1, "%.*s", COLS, t); conc[ROWS - 1] = col;
    redraw();
}
#define C_TXT  0xFFFF
#define C_DIM  0x7BEF
#define C_OK   0x07E0
#define C_BAD  0xF800
#define C_WARN 0xFFE0
/* a plan step may name only some checks ("w5500 udp.burst speed"): want() says whether a check runs.
   A word matches a check of that name and its sub-checks ("speed" = speed.down, speed.up, ...;
   "ping" = ping.box.56, ...); the way's own set-up (address, call, PPP) always runs and reports. */
static char only[160];
static bool want(const char *name) {
    if (!only[0]) return true;
    char w[160]; snprintf(w, sizeof w, "%s", only);
    for (char *t = strtok(w, " "); t; t = strtok(NULL, " ")) {
        size_t l = strlen(t);
        if (!strncmp(name, t, l) && (name[l] == 0 || name[l] == '.' || name[l] == '@')) return true;
    }
    return false;
}
static bool setup_result(const char *n) {
    static const char *const s[] = { "net", "ppp", "ser.dial", "ser.call", "modem", "w5500", "dhcp", "bba", "sd.init", "auto" };
    for (unsigned i = 0; i < sizeof s / sizeof s[0]; i++) { size_t l = strlen(s[i]); if (!strncmp(n, s[i], l) && (n[l] == 0 || n[l] == '.' || n[l] == '@')) return true; }
    return false;
}
static void vm_line(const char *s);
static bool plan_running;                        /* the automatic run: the VMU keeps its step count */
static void result(const char *name, char st, const char *fmt, ...) {
    if (!want(name) && !setup_result(name)) return;
    char v[96]; va_list a; va_start(a, fmt); vsnprintf(v, sizeof v, fmt, a); va_end(a);
    rep_add(&rep, name, st, "%s", v);
    char t[160]; snprintf(t, sizeof t, "%s %s %s", st == 'P' ? "ok  " : st == 'F' ? "FAIL" : st == 'S' ? "skip" : "    ", name, v);
    memmove(con[0], con[1], sizeof con[0] * (ROWS - 1)); memmove(conc, conc + 1, sizeof conc[0] * (ROWS - 1));
    snprintf(con[ROWS - 1], COLS + 1, "%.*s", COLS, t);
    conc[ROWS - 1] = st == 'P' ? C_OK : st == 'F' ? C_BAD : st == 'S' ? C_WARN : C_TXT;
    redraw();
    char vl[40]; snprintf(vl, sizeof vl, "%s %s", st == 'P' ? "ok" : st == 'F' ? "FAIL" : st == 'S' ? "skip" : "i", name);
    vm_line(vl);
}

/* ---------- controller ---------- */
static uint32_t buttons(void) {
    maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t *s = d ? (cont_state_t *)maple_dev_status(d) : NULL;
    return s ? s->buttons : 0;
}
static void vm_scroll_poll(void);
static uint32_t wait_button(uint32_t mask) {
    while (buttons() & mask) { vm_scroll_poll(); thd_sleep(20); }
    for (;;) { uint32_t b = buttons() & mask; if (b) return b; vm_scroll_poll(); thd_sleep(20); }
}

/* ---------- the VMU screen: dccheck without a TV (2026-12-17) ----------
   48 x 32 pixels, KallistiOS's 4x6 font: 12 characters on 5 rows. A menu is a list of its buttons and
   names, scrolled with the L and R triggers (the buttons pick, as on the TV); a test shows the mode, the
   step and the last line; at the end a checkmark with the passed, failed and skipped results. */
static vmufb_t vfb;
static enum { VM_NONE, VM_MENU, VM_STATUS, VM_DONE } vm_mode;
static char vm_title[13], vm_mode_txt[13], vm_step_txt[13], vm_msg[40];
static const char *vm_items[12]; static int vm_n, vm_top, vm_p, vm_f, vm_s;
static uint64_t vm_last;
static void vm_row(int r, const char *s) { vmufb_print_string_into(&vfb, NULL, 0, (unsigned)r * 6, 48, 6, 0, s); }
static void vm_draw(void) {
    vmufb_clear(&vfb);
    if (vm_mode == VM_MENU) {
        char t[16]; snprintf(t, sizeof t, "%-11.11s%c", vm_title, vm_top > 0 ? '^' : vm_top + 4 < vm_n ? 'v' : ' ');
        if (vm_top > 0 && vm_top + 4 < vm_n) t[11] = ':';               /* more both ways */
        vm_row(0, t);
        for (int i = 0; i < 4 && vm_top + i < vm_n; i++) vm_row(i + 1, vm_items[vm_top + i]);
    } else if (vm_mode == VM_STATUS) {
        vm_row(0, vm_mode_txt); vm_row(1, vm_step_txt);
        vmufb_print_string_into(&vfb, NULL, 0, 13, 48, 18, 0, vm_msg);   /* wraps over 3 rows */
    } else if (vm_mode == VM_DONE) {
        static const uint8_t check[32] = {                              /* 16 x 16, a row = 2 bytes, MSB left */
            0x00,0x00, 0x00,0x03, 0x00,0x07, 0x00,0x0E, 0x00,0x1C, 0x00,0x38, 0x00,0x70, 0xC0,0xE0,
            0xE1,0xC0, 0x73,0x80, 0x3F,0x00, 0x1E,0x00, 0x0C,0x00, 0x00,0x00, 0x00,0x00, 0x00,0x00 };
        vm_row(0, vm_title);
        vmufb_paint_area(&vfb, 0, 9, 16, 16, check);
        char t[16];
        snprintf(t, sizeof t, "pass %d", vm_p); vmufb_print_string_into(&vfb, NULL, 20, 7, 28, 6, 0, t);
        snprintf(t, sizeof t, "fail %d", vm_f); vmufb_print_string_into(&vfb, NULL, 20, 14, 28, 6, 0, t);
        snprintf(t, sizeof t, "skip %d", vm_s); vmufb_print_string_into(&vfb, NULL, 20, 21, 28, 6, 0, t);
    }
    for (int i = 0; i < 8; i++) {
        maple_device_t *d = maple_enum_type(i, MAPLE_FUNC_LCD);
        if (!d) break;
        vmufb_present(&vfb, d);
    }
    vm_last = timer_ms_gettime64();
}
static void vm_menu(const char *title, const char *const *items, int n) {
    vm_mode = VM_MENU; snprintf(vm_title, sizeof vm_title, "%s", title);
    vm_n = n > 12 ? 12 : n; vm_top = 0;
    for (int i = 0; i < vm_n; i++) vm_items[i] = items[i];
    vm_draw();
}
static void vm_status(const char *mode, const char *step) {
    vm_mode = VM_STATUS;
    snprintf(vm_mode_txt, sizeof vm_mode_txt, "%s", mode);
    snprintf(vm_step_txt, sizeof vm_step_txt, "%s", step);
    vm_msg[0] = 0; vm_draw();
}
static void vm_line(const char *s) {                    /* the newest line of a running test, a few times a second */
    if (vm_mode != VM_STATUS) return;
    while (*s == ' ') s++;
    snprintf(vm_msg, sizeof vm_msg, "%s", s);
    if (timer_ms_gettime64() - vm_last >= 250) vm_draw();
}
static void vm_done(const char *title, int p, int f, int s) {
    vm_mode = VM_DONE; snprintf(vm_title, sizeof vm_title, "%s", title);
    vm_p = p; vm_f = f; vm_s = s; vm_draw();
}
/* while a menu waits: the triggers scroll it (one row a pull) */
static void vm_scroll_poll(void) {
    static bool lt, rt;
    maple_device_t *d = maple_enum_type(0, MAPLE_FUNC_CONTROLLER);
    cont_state_t *s = d ? (cont_state_t *)maple_dev_status(d) : NULL;
    if (!s || vm_mode != VM_MENU) return;
    bool l = s->ltrig > 128, r = s->rtrig > 128;
    if (r && !rt && vm_top + 4 < vm_n) { vm_top++; vm_draw(); }
    if (l && !lt && vm_top > 0) { vm_top--; vm_draw(); }
    lt = l; rt = r;
}

static void progress(const char *fmt, ...);          /* rewrites the last screen line (below) */
/* ---------- SD card on the serial port (the cable's slot) ---------- */
static bool sd_there, sd_saved, sd_virt;
/* a marker before each SD step, with the time since this program started: two freezes stopped
   ~30 s after start inside the SD test (2026-12-11/12), one between the write and the delete */
static uint64_t t_start;
static void mk(const char *what) {
    unsigned long s = (unsigned long)((ms() - t_start) / 1000);
    show(C_DIM, "  > %s (%lu s)", what, s);
    rep_log(&rep, "sd step: %s at %lu s", what, s);
}
enum { SDT_READ = 1, SDT_FILE = 2, SDT_SHARED = 4, SDT_ALL = 7 };
static void sd_checks(unsigned what) {
    show(C_DIM, "SD card in the cable's slot...");
    mk("starting the card");
    if (sd_init() != 0) { sd_there = false; result("sd.init", 'S', "no SD card answered (none in the slot, or the cable serves none)"); return; }
    sd_there = true;
    uint64_t size = sd_get_size();
    sd_virt = size == 133120ull * 512;            /* the box's virtual card (VC_BLOCKS) */
    result("sd.init", 'P', "%lu MB", (unsigned long)(size / (1024 * 1024)));
    static uint8_t blk[64 * 512] __attribute__((aligned(32)));
    if (what & SDT_READ) {
    if (sd_read_blocks(0, 1, blk) != 0) result("sd.read0", 'F', "block 0 could not be read");
    else result("sd.read0", blk[510] == 0x55 && blk[511] == 0xAA ? 'P' : 'F', "block 0: signature %02X%02X", blk[510], blk[511]);
    mk("reading 1 MB");
    uint64_t t0 = ms(); int bad = 0, n = 0;
    for (uint32_t b = 0; b < 2048; b += 64, n += 64) if (sd_read_blocks(b, 64, blk) != 0) bad++;
    uint64_t dt = ms() - t0;
    result("sd.readspeed", bad ? 'F' : 'P', "%d KB in %lu ms = %lu KB/s, %d failed reads", n / 2, (unsigned long)dt, (unsigned long)(dt ? (uint64_t)n * 512 / dt : 0), bad);
    }
    if (!(what & (SDT_FILE | SDT_SHARED))) { mk("closing the card"); sd_shutdown(); return; }

    kos_blockdev_t dev; uint8_t pt = 0;
    if (sd_blockdev_for_partition(0, &dev, &pt) != 0) { result("sd.fat", 'F', "no first partition"); sd_shutdown(); return; }
    mk("mounting FAT");
    fs_fat_init();
    if (fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE) != 0) { result("sd.fat", 'F', "partition type %02X: not FAT", pt); sd_shutdown(); return; }
    int files = 0; file_t d = fs_open("/sd", O_RDONLY | O_DIR);
    if (d >= 0) { while (fs_readdir(d)) files++; fs_close(d); }
    result("sd.fat", 'P', "partition type %02X, %d entries in the root", pt, files);

    /* write, read back, delete: 256 KB with a pattern */
    if (what & SDT_FILE) {
    static uint8_t wb[16384], rb[16384];
    /* the box's virtual card (65 MB, no real card has that size) keeps openMenu's folder only, files up to a VMU image;
       there the file is read a second time after a pause, when it comes from the box's flash */
    bool virt = sd_virt;
    const char *sdf = virt ? "/sd/OPENMENU/DCCHECK.BIN" : "/sd/DCCHECK.BIN";
    int nk = virt ? 8 : 16;                       /* 16 KB each */
    if (virt) { mkdir("/sd/OPENMENU", 0755); result("sd.kind", 'I', "the box's virtual card: a 128 KB file in openMenu's folder"); }
    mk("writing DCCHECK.BIN");
    uint64_t tw = ms(); bool ok = true;
    FILE *f = fopen(sdf, "wb");
    if (!f) ok = false;
    for (int k = 0; ok && k < nk; k++) {
        for (int i = 0; i < (int)sizeof wb; i++) wb[i] = (uint8_t)(i * 7 + k * 13 + (i >> 8));
        if (fwrite(wb, 1, sizeof wb, f) != sizeof wb) ok = false;
    }
    if (f && fclose(f) != 0) ok = false;
    uint64_t dtw = ms() - tw;
    result("sd.write", ok ? 'P' : 'F', "%d KB in %lu ms = %lu KB/s", nk * 16, (unsigned long)dtw, (unsigned long)(dtw ? (uint32_t)nk * 16384u / dtw : 0));
    if (ok) {
        /* twice: a block wrong both times was written wrong; wrong only the first time was read stale.
           Each pass says at once what it found (a freeze after it then shows where), a read error with
           its errno and how long the failing read took, and whether the card still reads block 0 */
        int bad1 = 0;
        for (int pass = 0; pass < 2; pass++) {
            if (pass) {
                /* the box may have saved its traffic log meanwhile: read the file system again first */
                mk("mounting FAT again");
                fs_fat_unmount("/sd");
                thd_sleep(virt ? 15000 : 1000);     /* the box writes its flash 5 s after the W5500's last packet and 3 s after the card's last use */
                if (fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE) != 0) { result("sd.readback2", 'F', "the card's file system could not be read again"); break; }
            }
            mk(pass ? "reading it back again" : "reading it back");
            uint64_t tr = ms(); int bad = 0, err = 0; long first = -1; int got = -1, want = -1; uint64_t tfail = 0;
            f = fopen(sdf, "rb");
            if (!f) err = errno;
            for (int k = 0; f && k < nk; k++) {
                uint64_t t1 = ms();
                errno = 0;
                if (fread(rb, 1, sizeof rb, f) != sizeof rb) { err = errno ? errno : -1; tfail = ms() - t1; bad += 32 * (nk - k); first = (long)k * 16384; got = -2; break; }
                for (int i = 0; i < (int)sizeof wb; i++) wb[i] = (uint8_t)(i * 7 + k * 13 + (i >> 8));
                for (int s = 0; s < 32; s++) {               /* 512-byte sectors */
                    if (!memcmp(rb + s * 512, wb + s * 512, 512)) continue;
                    bad++;
                    if (first < 0) for (int i = s * 512; i < s * 512 + 512; i++) if (rb[i] != wb[i]) { first = (long)k * 16384 + i; got = rb[i]; want = wb[i]; break; }
                }
            }
            if (f) fclose(f); else bad = nk * 32;
            uint64_t dtr = ms() - tr;
            const char *nm = pass ? "sd.readback2" : "sd.readback";
            if (!f) result(nm, 'F', "the file could not be opened (errno %d)", err);
            else if (got == -2) result(nm, 'F', "read error at byte %ld (errno %d, that read took %lu ms), %d of %d sectors not read",
                                       first, err, (unsigned long)tfail, bad, nk * 32);
            else if (bad) result(nm, 'F', "%d of %d sectors differ, first at byte %ld (%02X, wanted %02X)", bad, nk * 32, first, got & 255, want & 255);
            else result(nm, pass && bad1 ? 'I' : 'P', pass && bad1 ? "same data now: the first read failed or was stale" : "same data, %lu ms = %lu KB/s",
                        (unsigned long)dtr, (unsigned long)(dtr ? (uint32_t)nk * 16384u / dtr : 0));
            if (bad && got == -2) {                          /* does the card still read at all? */
                uint64_t t1 = ms(); errno = 0;
                int r = sd_read_blocks(0, 1, blk);
                int e0 = errno; unsigned long d1 = (unsigned long)(ms() - t1);
                t1 = ms(); errno = 0;
                int r8 = sd_read_blocks(0, 8, blk);
                result("sd.after", r || r8 ? 'F' : 'I', "block 0 then 8 blocks at 0: %s (errno %d, %lu ms), %s (errno %d, %lu ms)",
                       r ? "fail" : "ok", e0, d1, r8 ? "fail" : "ok", errno, (unsigned long)(ms() - t1));
            }
            if (!pass) bad1 = bad;
            if (!bad1 && !virt) break;
        }
    }
    mk("deleting it");
    result("sd.delete", unlink(sdf) == 0 ? 'P' : 'F', "test file removed");
    }
    if (!(what & SDT_SHARED)) { mk("closing the card"); fs_fat_unmount("/sd"); sd_shutdown(); return; }

    /* by hand: the card shared with the box's web page while the Dreamcast keeps reading it */
    bool go = what != SDT_ALL;                   /* chosen on its own: no question */
    if (go) show(C_WARN, "On the page now: list, download and upload a file.");
    else {
    show(C_WARN, "Shared card check? Press X within 5 s, then on");
    show(C_WARN, "the page: list, download and upload a file.");
    show(C_DIM, " ");
    /* every dccheck hang so far stopped here (2026-12-11): the countdown shows whether the wait
       itself stops (a sleep that never returns) and the interrupt mask whether it could */
    { irq_mask_t m = irq_disable(); irq_restore(m);
      rep_log(&rep, "sd: before the wait: interrupt mask %lu, %lu ms", (unsigned long)((m >> 4) & 15), (unsigned long)ms()); }
    uint64_t until = ms() + 5000; int left = -1;
    while (ms() < until && !go) {
        int l = (int)((until - ms() + 999) / 1000);
        if (l != left) { left = l; progress("  waiting for X: %d s", l); }
        go = (buttons() & CONT_X) != 0; thd_sleep(20);
    }
    progress("  waiting for X: done");
    mk("wait over");
    }
    if (!go) result("sd.shared", 'S', "not run (X not pressed)");
    else {
        show(C_TXT, "60 s: 4 s reading, 6 s quiet (page writes go in the quiet parts)");
        uint64_t end = ms() + 60000, slow = 0; int rounds = 0, errs = 0, seen_new = 0, base = files;
        uint64_t start = ms();
        while (ms() < end) {
            if ((ms() - start) % 10000 >= 4000) { thd_sleep(100); continue; }   /* quiet: the page may take the card */
            uint64_t t0 = ms(); int now = 0;
            file_t dd = fs_open("/sd", O_RDONLY | O_DIR);
            if (dd >= 0) { while (fs_readdir(dd)) now++; fs_close(dd); } else errs++;
            if (sd_read_blocks(0, 64, blk) != 0) errs++;
            if (ms() - t0 > slow) slow = ms() - t0;
            if (now != base) { seen_new++; base = now; }
            rounds++;
            thd_sleep(200);
        }
        result("sd.shared", errs ? 'F' : 'P', "%d rounds, %d errors, slowest %lu ms, root changed %d times (the page's uploads)", rounds, errs, (unsigned long)slow, seen_new);
    }
    mk("closing the card");
    fs_fat_unmount("/sd");
    sd_shutdown();
}
/* ---------- the ISP settings in the Dreamcast's flash: every copy programs keep (isp.h) ---------- */
static uint8_t isp_part[16384]; static int isp_size;
static void isp_checks(void) {
    /* read straight from the flash chip, not through the BIOS (flashrom_info/flashrom_read): with
       the SD card on the serial port, the BIOS call broke the SD reads after it (52a4133: every first
       read failed) and hung when it came after them (a5b976f). The partition is fixed: 16 KB at
       0x1C000 of the 128 KB flash, mapped at 0xA0200000; it starts with "KATANA_FLASH". */
    const int start = 0x1C000, size = 0x4000;
    isp_size = 0;
    const volatile uint8_t *fl = (const volatile uint8_t *)(0xA0200000u + (uint32_t)start);
    for (int i = 0; i < size; i++) isp_part[i] = fl[i];
    if (memcmp(isp_part, "KATANA_FLASH", 12)) {
        result("isp", 'F', "the flash's settings part does not start with KATANA_FLASH (%02X %02X %02X %02X)",
               isp_part[0], isp_part[1], isp_part[2], isp_part[3]);
        return;
    }
    isp_size = size;
    isp_all_t a; isp_read(isp_part, (size_t)size, &a);
    char t[120];
    isp_set_text(&a.dk, t, sizeof t); result("isp.dreamkey", 'I', "%s", t);
    isp_set_text(&a.pw, t, sizeof t); result("isp.planetweb", 'I', "%s", t);
    isp_set_text(&a.sega, t, sizeof t); result("isp.sega", 'I', "%s", t);
    /* do the copies agree? (login and phone digits of each copy that has them) */
    const isp_set_t *sets[3] = { &a.dk, &a.pw, &a.sega };
    const char *names[3] = { "Dreamkey", "PlanetWeb", "SEGA" };
    int n = 0, shortn = 0; bool same = true; char d0[40] = "", l0[32] = "", dg[40];
    for (int i = 0; i < 3; i++) {
        if (!sets[i]->present) continue;
        isp_digits(sets[i]->phone, dg, sizeof dg);
        if (sets[i]->phone[0] && strlen(dg) < 7) shortn++;
        if (!n++) { strcpy(d0, dg); strcpy(l0, sets[i]->login); continue; }
        if ((dg[0] && d0[0] && strcmp(dg, d0)) || (sets[i]->login[0] && l0[0] && strcmp(sets[i]->login, l0))) same = false;
    }
    if (!n) result("isp.same", 'F', "no dial-up settings at all: set them in a browser or a game");
    else if (n == 1) result("isp.same", 'I', "only the %s copy: games that read another one see none", a.dk.present ? names[0] : a.pw.present ? names[1] : names[2]);
    else result("isp.same", same ? 'P' : 'F', same ? "the copies that are filled in agree" : "the copies differ: games see different settings");
    for (int i = 0; i < 3; i++)                       /* a copy that is there but has no number: games that read it dial nothing useful */
        if (sets[i]->present && !sets[i]->phone[0] && n > 1)
            result("isp.empty", 'F', "the %s copy has no phone number or login; games that read it see none", names[i]);
    if (shortn) result("isp.phone", 'F', "a number shorter than 7 digits: Alien Front Online needs one like 111-1111");
    /* the blocks themselves, for the full report (they hold passwords: those bytes are left out) */
    static const uint16_t ids[] = { 0x80, 0x81, 0x82, 0x83, 0x84, 0xC0, 0xC1, 0xC2, 0xC6, 0xC7, 0xC8, 0xE0, 0xE8, 0xE9, 0xEB };
    for (size_t k = 0; k < sizeof ids / sizeof ids[0]; k++) {
        const uint8_t *b = isp_block(isp_part, (size_t)size, ids[k]);
        if (!b) continue;
        uint8_t c[64]; memcpy(c, b, 64);
        if (ids[k] == 0xC6) memset(c + 34, '*', 16);
        if (ids[k] == 0xC0) memset(c + 38, '*', 16);
        if (ids[k] == 0xE9) memset(c + 42, '*', 20);
        char hx[140]; for (int i = 0; i < 64; i++) snprintf(hx + 2 * i, 3, "%02X", c[i]);
        rep_log(&rep, "isp block %02X: %s", ids[k], hx);
    }
}

static void sd_save_report(const char *text, size_t n) {
    if (!sd_there || sd_virt) return;             /* the virtual card keeps only openMenu's folder; the box has the report anyway */
    /* each step on the screen: the "all" SD test stopped somewhere here after sd.after_isp (2026-12-13) */
    kos_blockdev_t dev; uint8_t pt;
    progress("saving the report on the card: starting the card...");
    if (sd_init() != 0) { show(C_BAD, "report not saved: the card did not start"); return; }
    progress("saving the report on the card: mounting...");
    if (sd_blockdev_for_partition(0, &dev, &pt) != 0 || fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE) != 0) {
        show(C_BAD, "report not saved: no FAT on the card"); sd_shutdown(); return;
    }
    progress("saving the report on the card: DCCHECK.TXT (%u bytes)...", (unsigned)n);
    FILE *f = fopen("/sd/DCCHECK.TXT", "w");
    if (f) { sd_saved = fwrite(text, 1, n, f) == n; fclose(f); }
    progress("saving the report on the card: DCISP.BIN...");
    if (isp_size > 0 && (f = fopen("/sd/DCISP.BIN", "w"))) { fwrite(isp_part, 1, (size_t)isp_size, f); fclose(f); }   /* the whole settings partition, to compare */
    progress("saving the report on the card: unmounting...");
    fs_fat_unmount("/sd");
    sd_shutdown();
    progress("saving the report on the card: done");
}

/* ---------- serial: AT commands to the ESP32's modem stub through the cable ---------- */
static void ser_open(int baud) {
    scif_set_parameters(baud, 1);
    scif_init();
    scif_set_irq_usage(1);
    while (scif_read() != -1) {}
}
/* send cmd, wait for want; 1 = seen, 0 = timeout, -1 = ERROR / NO CARRIER */
static int at(const char *cmd, const char *want, int tmo_ms, char *got, size_t cap) {
    size_t n = 0; got[0] = 0;
    for (const char *c = cmd; *c; c++) scif_write(*c);
    scif_write('\r'); scif_flush();
    uint64_t end = ms() + (uint64_t)tmo_ms;
    while (ms() < end) {
        int c = scif_read();
        if (c < 0) { thd_sleep(2); continue; }
        if (n < cap - 1 && c >= 32 && c < 127) { got[n++] = (char)c; got[n] = 0; }
        else if (n < cap - 1 && c == '\n') { got[n++] = ' '; got[n] = 0; }
        if (strstr(got, want)) return 1;
        if (strstr(got, "ERROR") || strstr(got, "NO CARRIER")) return -1;
    }
    return 0;
}
/* the cable follows the Dreamcast's rate: how long until the stub answers at this rate */
static bool at_rate(int baud) {
    char got[96];
    ser_open(baud);
    uint64_t t0 = ms(); int tries = 0;
    while (ms() - t0 < 8000) {
        tries++;
        if (at("AT", "OK", 400, got, sizeof got) == 1) {
            result("ser.at", 'P', "%d baud: OK after %lu ms (%d tries)", baud, (unsigned long)(ms() - t0), tries);
            return true;
        }
    }
    result("ser.at", 'F', "%d baud: no OK in 8 s (last: %.40s)", baud, got);
    return false;
}

/* ---------- network helpers ---------- */
static uint8_t box_ip[4];
static volatile int ping_want = -1, ping_got;
static volatile uint64_t ping_us;
static void echo_cb(const uint8_t *ip, uint16_t seq, uint64_t delta_us, uint8_t ttl, const uint8_t *d, size_t len) {
    (void)ip; (void)ttl; (void)d; (void)len;
    if (seq == ping_want) { ping_us = delta_us; ping_got = 1; }
}
/* one short ping, within tmo_ms (ping_us: how long it took) */
static bool ping_once(const uint8_t *ip, int tmo_ms) {
    static int q = 5000; static const uint8_t d[32];
    net_icmp_echo_cb = echo_cb;
    ping_got = 0; ping_want = q = q < 9000 ? q + 1 : 5000;
    net_icmp_send_echo(net_default_dev, ip, 0xDCC, (uint16_t)q, d, sizeof d);
    for (uint64_t end = ms() + (uint64_t)tmo_ms; !ping_got && ms() < end; ) thd_sleep(2);
    return ping_got != 0;
}
static void ping_test(const char *name, int size, int count) {
    static uint8_t data[1472];
    for (int i = 0; i < size; i++) data[i] = (uint8_t)i;
    net_icmp_echo_cb = echo_cb;
    int got = 0; uint64_t mn = ~0ull, mx = 0, sum = 0;
    for (int i = 0; i < count; i++) {
        ping_got = 0; ping_want = 1000 + i;
        net_icmp_send_echo(net_default_dev, box_ip, 0xDCC, (uint16_t)(1000 + i), data, (size_t)size);
        uint64_t end = ms() + 2000;
        while (!ping_got && ms() < end) thd_sleep(2);
        if (ping_got) { got++; sum += ping_us; if (ping_us < mn) mn = ping_us; if (ping_us > mx) mx = ping_us; }
        thd_sleep(100);
    }
    if (!got) { result(name, 'F', "%d bytes: no answer from the box (%d sent)", size, count); return; }
    result(name, got == count ? 'P' : 'F', "%d bytes: %d/%d answered, %lu/%lu/%lu ms min/avg/max", size, got, count,
           (unsigned long)(mn / 1000), (unsigned long)(sum / got / 1000), (unsigned long)(mx / 1000));
}

static bool resolve(const char *name, struct in_addr *out, uint32_t *took_ms) {
    struct addrinfo hints, *ai = NULL;
    memset(&hints, 0, sizeof hints); hints.ai_family = AF_INET;
    uint64_t t0 = ms();
    int e = getaddrinfo(name, NULL, &hints, &ai);
    *took_ms = (uint32_t)(ms() - t0);
    if (e != 0 || !ai) return false;
    *out = ((struct sockaddr_in *)ai->ai_addr)->sin_addr;
    freeaddrinfo(ai);
    return true;
}

/* UDP: send once, collect what comes back for tmo_ms (several packets: appended) */
static int udp_ask(struct in_addr to, int port, const void *q, size_t qn, uint8_t *a, size_t cap, int tmo_ms, uint32_t *first_ms, int *pkts) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr = to;
    uint64_t t0 = ms();
    if (sendto(s, q, qn, 0, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); return -1; }
    size_t have = 0; *pkts = 0; *first_ms = 0;
    while (ms() - t0 < (uint64_t)tmo_ms) {
        int k = recvfrom(s, a + have, cap - have, MSG_DONTWAIT, NULL, NULL);
        if (k > 0) { if (!*pkts) *first_ms = (uint32_t)(ms() - t0); (*pkts)++; have += (size_t)k; if (have >= cap) break; }
        else thd_sleep(5);
    }
    close(s);
    return (int)have;
}

/* TCP: an HTTP request; returns the status code, *bytes = everything received */
static const char *path_name = "?";
/* the speed tests' names carry the way or the serial rate when one report has several ("speed.down@1.5M") */
static char stag[8];
static const char *stag_sfx = "";                  /* "f": the run with dccheck's own serial receiver */
static int sp_rate;                                /* the plan's "speed serial <rate>": only that rate */
/* what the Dreamcast's serial port took in (the counted device, sio_rx) */
static struct { uint32_t bytes, good, bad, full, paused, maxcall; uint16_t fcs; uint32_t n; bool esc; } sio;
/* dccheck's own receiver (sr_irq): used by the next serial call, and what it counted */
static bool sio_own;
static volatile struct { uint32_t orun, ferr, full, top, fifo; } sr;
static const char *nm(const char *base) {
    static char b[4][24]; static int i;
    i = (i + 1) & 3;
    snprintf(b[i], sizeof b[i], "%s%s", base, stag);
    return b[i];
}
static int ser_bps = 115200;                     /* the serial line's rate in this call (the SCIF's real rate) */
static const char *ser_user = "dream", *ser_pass = "cast";   /* ser_call's login (DCNet wants its own password) */
static void set_box_ip(void);
static void send_report(const char *sec);
static void plan_fetch(struct in_addr box); static bool plan_armed;
static void dcnet_test(unsigned way);
static int http_get_buf(struct in_addr ip, const char *path, uint8_t *buf, size_t cap, size_t *len, int tmo_ms, bool prog);
/* dccheck's line test (box: burst.c, UDP 32771): 48 datagrams of 1024 bytes from the box, paced to
   the line. Games use their own network code, not KallistiOS's TCP (whose FIN handling made page
   downloads look stalled, 2026-12-12), so this is the link's verdict: every datagram, every byte. */
static void line_burst(void) {
    enum { N = 48, SZ = 1024 };
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { result(nm("udp.burst"), 'F', "no socket"); return; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(32771); memcpy(&sa.sin_addr.s_addr, box_ip, 4);
    net_ipv4_stats_t st0 = net_ipv4_get_stats();
    char req[32]; int rn = snprintf(req, sizeof req, "DCBURST %d %d", N, SZ);
    uint64_t t0 = ms();
    if (sendto(s, req, (size_t)rn, 0, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); result(nm("udp.burst"), 'F', "could not ask the box"); return; }
    static uint8_t b[1500]; static uint8_t seen[N];
    memset(seen, 0, sizeof seen);
    int ok = 0, wrong = 0, first_wrong = -1; uint64_t t_first = 0, t_last = 0;
    while (ms() - t0 < 20000) {
        int k = recvfrom(s, b, sizeof b, MSG_DONTWAIT, NULL, NULL);
        if (k > 0) {
            int i = b[0] << 8 | b[1];
            if (!t_first) t_first = ms();
            t_last = ms();
            bool good = k == SZ && i < N;
            for (int j = 4; good && j < SZ; j++) if (b[j] != (uint8_t)(i * 7 + j * 13 + (j >> 8))) good = false;
            if (good && !seen[i]) { seen[i] = 1; ok++; }
            else if (!good) { wrong++; if (first_wrong < 0) first_wrong = i; }
            if (ok == N) break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (t_last && ms() - t_last > 3000) break;       /* the rest is not coming */
            thd_sleep(5);
        } else break;
    }
    close(s);
    net_ipv4_stats_t st1 = net_ipv4_get_stats();
    uint32_t dt = t_last > t_first ? (uint32_t)(t_last - t_first) : 0;
    char miss[48]; int mn = 0, nmiss = 0; miss[0] = 0;          /* which ones: a pattern says where they went */
    for (int i = 0; i < N; i++) if (!seen[i]) {
        nmiss++;
        if (mn < (int)sizeof miss - 8) mn += snprintf(miss + mn, sizeof miss - (size_t)mn, "%s%d", mn ? "," : "", i);
    }
    uint32_t badck = st1.pkt_recv_bad_chksum - st0.pkt_recv_bad_chksum, badsz = st1.pkt_recv_bad_size - st0.pkt_recv_bad_size;
    rep_log(&rep, "udp.burst detail: missing %s; damaged %d (first %d); IP checksum errors %lu, bad sizes %lu; %lu ms",
            nmiss ? miss : "none", wrong, first_wrong, (unsigned long)badck, (unsigned long)badsz, (unsigned long)dt);
    if (!t_first) { result(nm("udp.burst"), 'F', "nothing came back (a box older than 0.5.0.3 has no line test)"); return; }
    result(nm("udp.burst"), ok == N && !wrong ? 'P' : 'F', "%d/%d arrived, %d damaged, %lu KB/s%s%s", ok, N, wrong,
           (unsigned long)(dt ? (uint32_t)ok * SZ / dt : 0), nmiss ? "; missing " : "", nmiss ? miss : "");
}

/* The W5500's MISO sweep (plan step "w5500 miso.sweep"; only when named: it changes the cable): the
   raw read below and the line test at each MISO edge setting (miso_sweep). The cable goes back to its
   default by itself 30 s after the last setting, if the last "set" is lost. */
static int http(struct in_addr ip, const char *host, const char *method, const char *path, const char *body, size_t bn,
                size_t *bytes, uint32_t *took_ms, int tmo_ms);
static bool cable_set(const char *lines) {
    char body[160]; int bn = snprintf(body, sizeof body, "dc1\n%s", lines);
    size_t by = 0; uint32_t tk = 0;
    struct in_addr box; memcpy(&box.s_addr, box_ip, 4);
    int c = http(box, "box", "POST", "/api/dc1", body, (size_t)bn, &by, &tk, 4000);
    thd_sleep(200);
    return c == 200;
}
static void sweep_burst(int n, int *ok, int *wrong) {
    enum { SZ = 1024 };
    *ok = *wrong = 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(32771); memcpy(&sa.sin_addr.s_addr, box_ip, 4);
    char req[32]; int rn = snprintf(req, sizeof req, "DCBURST %d %d", n, SZ);
    uint64_t t0 = ms(), tl = 0;
    if (sendto(s, req, (size_t)rn, 0, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); return; }
    static uint8_t b[1500], seen[128];
    memset(seen, 0, sizeof seen);
    while (ms() - t0 < 15000) {
        int k = recvfrom(s, b, sizeof b, MSG_DONTWAIT, NULL, NULL);
        if (k > 0) {
            int i = b[0] << 8 | b[1];
            tl = ms();
            bool good = k == SZ && i < n && i < 128;
            for (int j = 4; good && j < SZ; j++) if (b[j] != (uint8_t)(i * 7 + j * 13 + (j >> 8))) good = false;
            if (good && !seen[i]) { seen[i] = 1; (*ok)++; } else if (!good) (*wrong)++;
            if (*ok == n) break;
        } else if (tl && ms() - tl > 2000) break;
        else if (!tl && ms() - t0 > 5000) break;
        else thd_sleep(3);
    }
    close(s);
}
/* What the Dreamcast reads from the cable, with no network in between: a 1 KB pattern written into the
   emulated W5500's socket-0 TX buffer (writes come through whole: speed.up loses nothing) and read back
   with KallistiOS's own burst read (scif_spi_read_data, as w5500_adapter reads a frame), with
   interrupts on as always, then off. Every wrong bit is checked against its neighbours: KallistiOS
   stores CLK high and then loads RXD, with interrupts on; an interrupt between the two makes the load
   late, and a cable that has already put out the next bit is read as that next bit (2026-12-17:
   5-8 % of 1 KB datagrams had bad UDP checksums at every rate and every MISO delay). */
static bool w55_up_quiet(struct in_addr *box); static void w5500_off(void);
static uint8_t raw_pat[1024], raw_rd[1024];
static void raw_frame(const uint8_t *hdr, uint8_t *rd, const uint8_t *wr, size_t n, bool noirq) {
    scif_spi_set_cs(0);
    scif_spi_write_data(hdr, 3);
    if (wr) scif_spi_write_data(wr, n);
    else if (noirq) { irq_mask_t m = irq_disable(); scif_spi_read_data(rd, n); irq_restore(m); }
    else scif_spi_read_data(rd, n);
    scif_spi_set_cs(1);
}
static int raw_bit(const uint8_t *p, int g) { return g < 0 || g >= 8192 ? -1 : (p[g >> 3] >> (7 - (g & 7))) & 1; }
/* dccheck's own slow read: the same port register as KallistiOS (SCSPTR2: CTS is the clock, RXD the
   data in, RTS low is the chip select), each phase ~10 register reads long, interrupts off, and RXD
   sampled where the cable's mode keeps it still: just before the rising edge for "rise" (the bit has
   been out since the previous rising edge), late in the high phase for "fall" (out since the previous
   falling edge). Session 7: KallistiOS's own read got ~6 % of 1 KB reads wrong in both modes and with
   interrupts off too; if this one reads right the cause is when KallistiOS samples, else the signal. */
#define RAW_SCSPTR2 (*(volatile uint16_t *)0xFFE80020)
static void raw_slow_read(uint8_t *rd, size_t n, bool fall) {
    const uint16_t lo = 0x80 | 0x20 | 0x02 | 0x01, hi = lo | 0x10;   /* RTSIO CTSIO SPB2IO SPB2DT; RTS low; CTS = clock */
    irq_mask_t m = irq_disable();
    for (size_t i = 0; i < n; i++) {
        uint8_t b = 0;
        for (int k = 0; k < 8; k++) {
            int v = 0;
            RAW_SCSPTR2 = lo;
            for (int w = 0; w < 9; w++) (void)RAW_SCSPTR2;
            if (!fall) v = RAW_SCSPTR2 & 1;
            RAW_SCSPTR2 = hi;
            for (int w = 0; w < 9; w++) (void)RAW_SCSPTR2;
            if (fall) v = RAW_SCSPTR2 & 1;
            b = (uint8_t)(b << 1 | v);
        }
        rd[i] = b;
    }
    RAW_SCSPTR2 = lo;
    irq_restore(m);
}
static void spi_raw(bool fall, const char *tag) {
    enum { N = 1024, R = 400 };
    for (int i = 0; i < N; i++) raw_pat[i] = (uint8_t)((i * 37) ^ (i >> 3) ^ (i & 64 ? 0x55 : 0xA3));
    if (scif_spi_init() < 0) { char e[20]; snprintf(e, sizeof e, "miso.sweep.%s", tag); result(e, 'S', "the serial port is not free for SPI"); return; }
    static const uint8_t hw[3] = { 0x00, 0x00, (2 << 3) | 4 }, hr[3] = { 0x00, 0x00, (2 << 3) };   /* socket 0 TX buffer at 0 */
    raw_frame(hw, NULL, raw_pat, N, false);
    static const char *const how[3] = { "irq", "noi", "slo" };   /* KallistiOS's read, the same with interrupts off, the slow read */
    for (int mode = 0; mode < 3; mode++) {
        uint32_t bad_reads = 0, bits = 0, nx = 0, pv = 0, both = 0, none = 0, pos[8] = { 0 }, grp[4] = { 0 }, shown = 0;
        uint64_t t0 = ms();
        for (int r = 0; r < R; r++) {
            if (mode < 2) raw_frame(hr, raw_rd, NULL, N, mode == 1);
            else { scif_spi_set_cs(0); scif_spi_write_data(hr, 3); raw_slow_read(raw_rd, N, fall); scif_spi_set_cs(1); }
            bool bad = false;
            for (int i = 0; i < N; i++) {
                uint8_t x = raw_rd[i] ^ raw_pat[i];
                if (!x) continue;
                bad = true; grp[i & 3]++;
                if (shown < 3) { shown++; rep_log(&rep, "raw %s %s: read %d byte %d: %02x, should be %02x (before %02x, after %02x)", tag, how[mode], r, i,
                                                 raw_rd[i], raw_pat[i], i ? raw_pat[i - 1] : 0, i < N - 1 ? raw_pat[i + 1] : 0); }
                for (int k = 0; k < 8; k++) if (x >> (7 - k) & 1) {
                    int g = i * 8 + k, got = (raw_rd[i] >> (7 - k)) & 1;
                    bool n = raw_bit(raw_pat, g + 1) == got, p = raw_bit(raw_pat, g - 1) == got;
                    bits++; pos[k]++;
                    if (n && p) both++; else if (n) nx++; else if (p) pv++; else none++;
                }
            }
            if (bad) bad_reads++;
        }
        char snm[20]; snprintf(snm, sizeof snm, "miso.sweep.%s.%s", tag, how[mode]);
        result(snm, bad_reads ? 'F' : 'P', "%lu/%d reads wrong, %lu bits: next %lu prev %lu both %lu none %lu",
               (unsigned long)bad_reads, R, (unsigned long)bits, (unsigned long)nx, (unsigned long)pv, (unsigned long)both, (unsigned long)none);
        rep_log(&rep, "raw %s %s: %lu ms; wrong bits by bit 7..0: %lu %lu %lu %lu %lu %lu %lu %lu; wrong bytes by place in 4: %lu %lu %lu %lu",
                tag, how[mode], (unsigned long)(ms() - t0),
                (unsigned long)pos[0], (unsigned long)pos[1], (unsigned long)pos[2], (unsigned long)pos[3],
                (unsigned long)pos[4], (unsigned long)pos[5], (unsigned long)pos[6], (unsigned long)pos[7],
                (unsigned long)grp[0], (unsigned long)grp[1], (unsigned long)grp[2], (unsigned long)grp[3]);
    }
    scif_spi_shutdown();
}
static void miso_sweep(void) {
    /* The cable's MISO timing and pad. Up to 0.5.0.21 the delay and the edge never reached the hardware
       (PIO instruction memory is write-only, w5_miso_model.h), so sessions 5-7 compared the same setting
       with itself. Every wrong bit was the next bit: KallistiOS's RXD load came late, after the cable had
       moved on. r0: as built. r8: the next bit 32 ns later. f0: at the falling edge, as a real W5500 (no
       stall can read the next bit; it must be out within the short clock-low time). f0n: the same 8 ns
       sooner (no input synchronizer). p2, p12: the pad at 2 and 12 mA (the signal, not the time).
       Each: the raw read three ways, then the line test. A setting that breaks the link is waited out
       (the cable goes back by itself 30 s after the last change) and the sweep goes on. */
    static const struct { uint8_t ma, delay; bool fall, nosync; const char *tag; } set[] = {
        { 4, 0, false, false, "r0" }, { 4, 0, true, false, "f0" }, { 4, 0, true, true, "f0n" },
        { 4, 8, false, false, "r8" }, { 2, 0, false, false, "p2" }, { 12, 0, false, false, "p12" } };
    enum { NS = sizeof set / sizeof set[0], PER = 2, N = 128 };
    int best = -1, best_bad = 1 << 30;
    struct in_addr bx;
    for (int k = 0; k < NS; k++) {
        char nm[20]; snprintf(nm, sizeof nm, "miso.sweep.%s", set[k].tag);
        char ds[48]; snprintf(ds, sizeof ds, "%s edge +%u%s, %u mA", set[k].fall ? "falling" : "rising", (unsigned)set[k].delay, set[k].nosync ? " no sync" : "", (unsigned)set[k].ma);
        progress("MISO %d of %d: %s...", k + 1, NS, ds);
        char l[160]; snprintf(l, sizeof l, "set w5500.miso.delay %u\nset w5500.miso.edge %s\nset w5500.miso.sync %s\n"
                              "set w5500.miso.drive %u\nset w5500.miso.slew slow\n", (unsigned)set[k].delay, set[k].fall ? "fall" : "rise",
                              set[k].nosync ? "off" : "on", (unsigned)set[k].ma);
        bool told = k == 0 || cable_set(l);        /* the default needs no change */
        uint64_t t_set = ms();
        /* the raw read needs the serial port to itself: the network goes down meanwhile; the cable
           applies a setting before it answers, so a lost answer still leaves it set */
        net_shutdown(); w5500_off();
        spi_raw(set[k].fall, set[k].tag);
        if (!w55_up_quiet(&bx)) {
            result(nm, 'I', "%s; no network at this setting", told ? "set" : "answer lost");
            uint64_t w = ms() - t_set;
            progress("MISO: the link is down at %s; the cable goes back by itself in 30 s...", ds);
            if (w < 31000) thd_sleep((int)(31000 - w));
            net_shutdown(); w5500_off();
            if (!w55_up_quiet(&bx)) { result("miso.sweep.best", 'F', "no network after the cable went back: sweep ended"); return; }
            continue;
        }
        net_udp_stats_t u0 = net_udp_get_stats();
        int ok = 0, wrong = 0, sent = 0;
        for (int r = 0; r < PER; r++) { int o, w; sweep_burst(N, &o, &w); ok += o; wrong += w; sent += N; if (!o) break; }
        net_udp_stats_t u1 = net_udp_get_stats();
        uint32_t bad = u1.pkt_recv_bad_chksum - u0.pkt_recv_bad_chksum;
        int lost = sent - ok;
        result(nm, 'I', "%s: %d/%d arrived, %lu bad sum, %d damaged", ds,
               ok, sent, (unsigned long)bad, wrong);
        if (ok && lost + wrong < best_bad) { best_bad = lost + wrong; best = k; }
    }
    if (!cable_set("set w5500.miso.delay 0\nset w5500.miso.edge rise\nset w5500.miso.sync on\nset w5500.miso.drive 4\nset w5500.miso.slew slow\n")) {
        progress("MISO: no answer; the cable goes back by itself in 30 s...");
        thd_sleep(31000);
        if (!net_default_dev || !net_default_dev->ip_addr[0]) { net_shutdown(); w5500_off(); w55_up_quiet(&bx); }
    }
    if (best < 0) { result("miso.sweep.best", 'F', "no setting got datagrams through"); return; }
    result("miso.sweep.best", best_bad == 0 ? 'P' : 'F', "%s: %d of %d lost or damaged; back at the default",
           set[best].tag, best_bad, PER * N);
}

/* the speed down to the Dreamcast (box: burst.c "DCSPEED"): steps of rising rates; the fastest step
   that arrived whole (98 % or more: one datagram in 50 may be a game's ordinary loss) is the way's
   speed, the most that arrived in any step its top. Serial and modem steps are around the line rate. */
static bool serial_way(void) { return !strcmp(path_name, "serial") || !strcmp(path_name, "modem"); }
static void speed_down(void) {
    const int SZ = serial_way() ? 512 : 1024, STEP = serial_way() ? 2000 : 1000;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { result(nm("speed.down"), 'F', "no socket"); return; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(32771); memcpy(&sa.sin_addr.s_addr, box_ip, 4);
    char req[32]; int rn = snprintf(req, sizeof req, "DCSPEED %d %d", SZ, STEP);
    if (sendto(s, req, (size_t)rn, 0, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); result(nm("speed.down"), 'F', "could not ask the box"); return; }
    enum { MS = 12 };
    static uint8_t b[1500];
    static uint32_t got[MS]; static uint64_t f0[MS], f1[MS];
    memset(got, 0, sizeof got); memset(f0, 0, sizeof f0); memset(f1, 0, sizeof f1);
    int ns = 0; uint16_t kbs[MS] = { 0 }, sent[MS] = { 0 }; bool end = false;
    uint64_t t0 = ms(), tl = ms();
    progress("speed down: measuring (up to %d s)...", 12 * STEP / 1000 + 4);
    while (!end && ms() - t0 < 60000) {
        int k = recvfrom(s, b, sizeof b, MSG_DONTWAIT, NULL, NULL);
        if (k >= 12 && !memcmp(b, "DCSD", 4)) {
            int st = b[4];
            if (st < MS) { if (!got[st]) f0[st] = ms(); got[st]++; f1[st] = ms(); }
            tl = ms();
        } else if (k >= 6 && !memcmp(b, "DCSE", 4)) {
            ns = b[5] < MS ? b[5] : MS;
            for (int i = 0; i < ns && 9 + i * 4 < k; i++) {
                kbs[i] = (uint16_t)(b[6 + i * 4] << 8 | b[7 + i * 4]);
                sent[i] = (uint16_t)(b[8 + i * 4] << 8 | b[9 + i * 4]);
            }
            end = true;
        } else if (k <= 0) {
            if (ms() - tl > 8000) break;
            thd_sleep(2);
        }
    }
    close(s);
    if (!end) {           /* the box's log says whether it ran the test: then everything to here was lost */
        uint32_t any = 0; for (int i = 0; i < MS; i++) any += got[i];
        if (any) result(nm("speed.down"), 'F', "%lu datagrams arrived, but not the box's step list (lost on the way)", (unsigned long)any);
        else result(nm("speed.down"), 'F', "nothing arrived from the box (its log says whether it sent: then all were lost on the way)");
        return;
    }
    int clean = -1; uint32_t top = 0; char st[72]; int sn = 0;
    for (int i = 0; i < ns; i++) {
        uint32_t pc = sent[i] ? got[i] * 100 / sent[i] : 0;
        if (pc >= 98 && clean == i - 1) clean = i;
        uint32_t dt = f1[i] > f0[i] ? (uint32_t)(f1[i] - f0[i]) : 0;
        uint32_t kb = dt && got[i] > 1 ? (got[i] - 1) * (uint32_t)SZ / dt : 0;    /* KB/s as it arrived */
        if (kb > top) top = kb;
        if (sn < (int)sizeof st - 12) sn += snprintf(st + sn, sizeof st - (size_t)sn, "%s%u:%lu%%", sn ? " " : "", kbs[i], (unsigned long)pc);
        rep_log(&rep, "speed.down step %d: %u KB/s offered, %u sent, %lu arrived, %lu KB/s as it arrived", i, kbs[i], sent[i],
                (unsigned long)got[i], (unsigned long)kb);
    }
    if (clean < 0) result(nm("speed.down"), 'F', "lost more than 2%% even at %u KB/s; top %lu KB/s", kbs[0], (unsigned long)top);
    else result(nm("speed.down"), 'P', "%u KB/s without loss%s; top %lu KB/s", kbs[clean], clean == ns - 1 ? " (the box's top step)" : "",
                (unsigned long)top);
    result(nm("speed.steps"), 'I', "%s", st);
}

/* the speed up from the Dreamcast (box: burst.c "DCUP"), in steps of rising rates like the speed down.
   KallistiOS's sendto takes more than the way carries and drops the rest unseen (0.5.0.8 over the
   W5500: "sent" 36828 datagrams in 3 s, 115 arrived), so the Dreamcast paces each step itself and the
   box counts what arrived per step: the fastest step that arrived whole is the speed up. */
static void speed_up(void) {
    const bool line = serial_way();
    const int SZ = line ? 512 : 1024, STEP = line ? 2000 : 1000;
    enum { MS = 12 };
    uint32_t rate[MS]; int ns = 0;                       /* bytes a second offered per step */
    if (line) {
        uint32_t r = (uint32_t)(!strcmp(path_name, "modem") ? 33600 : ser_bps) / 10 * 94 / 100;   /* the payload share on the wire */
        static const uint16_t pc[] = { 50, 75, 90, 100, 110, 125 };
        for (unsigned i = 0; i < sizeof pc / sizeof pc[0]; i++) rate[ns++] = r * pc[i] / 100;
    } else {
        static const uint16_t kw[] = { 50, 100, 200, 300, 400, 500, 600, 800, 1000 };
        static const uint16_t kb[] = { 100, 200, 400, 800, 1200, 1600, 2400, 3200, 4800 };
        const uint16_t *k = !strcmp(path_name, "bba") ? kb : kw;
        for (int i = 0; i < 9; i++) rate[ns++] = (uint32_t)k[i] * 1024;
    }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { result(nm("speed.up"), 'F', "no socket"); return; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(32771); memcpy(&sa.sin_addr.s_addr, box_ip, 4);
    static uint8_t b[1500];
    static uint8_t sid = 1;
    sid = (uint8_t)(sid + 1); if (sid == 'E' || !sid) sid = 1;
    for (int j = 11; j < SZ; j++) b[j] = (uint8_t)(j * 13);
    memcpy(b, "DCUP", 4); b[4] = sid; b[9] = 'S';
    uint32_t sent[MS] = { 0 }, refused[MS] = { 0 }, n = 0;
    for (int st = 0; st < ns; st++) {
        progress("speed up: step %d of %d, %lu KB/s...", st + 1, ns, (unsigned long)(rate[st] / 1024));
        b[10] = (uint8_t)st;
        uint64_t t0 = ms();
        for (;;) {
            uint64_t el = ms() - t0;
            if (el >= (uint64_t)STEP) break;
            uint32_t due = (uint32_t)((uint64_t)rate[st] * el / 1000 / (uint32_t)SZ) + 1;
            if (sent[st] + refused[st] >= due) { thd_sleep(1); continue; }       /* ahead: one tick (10 ms) */
            b[5] = (uint8_t)(n >> 24); b[6] = (uint8_t)(n >> 16); b[7] = (uint8_t)(n >> 8); b[8] = (uint8_t)n;
            if (sendto(s, b, (size_t)SZ, 0, (struct sockaddr *)&sa, sizeof sa) < 0) refused[st]++;
            else { sent[st]++; n++; }
        }
        thd_sleep(line ? 1500 : 300);                          /* the line empties between the steps */
    }
    char q[32]; int qn = snprintf(q, sizeof q, "DCUPEND %lu", (unsigned long)n);
    static char ans[600]; bool got_ans = false;
    unsigned long rn = 0, rb = 0, rms = 0;
    for (int tries = 0; tries < 5 && !got_ans; tries++) {
        sendto(s, q, (size_t)qn, 0, (struct sockaddr *)&sa, sizeof sa);
        uint64_t tw = ms();
        while (ms() - tw < 1000) {
            int k = recvfrom(s, ans, sizeof ans - 1, MSG_DONTWAIT, NULL, NULL);
            if (k > 0) { ans[k] = 0; if (sscanf(ans, "DCUPRES %lu %lu %lu", &rn, &rb, &rms) == 3) { got_ans = true; break; } }
            else thd_sleep(10);
        }
    }
    close(s);
    if (!got_ans) { result(nm("speed.up"), 'F', "the box did not answer (older than 0.5.0.8?)"); return; }
    uint32_t got[MS] = { 0 }, gb[MS] = { 0 }, gms[MS] = { 0 }; bool stepped = false;
    for (char *p = strchr(ans + 8, ' '); p; p = strchr(p + 1, ' ')) {
        unsigned st; unsigned long a1, a2, a3;
        if (sscanf(p + 1, "%u:%lu:%lu:%lu", &st, &a1, &a2, &a3) == 4 && st < MS) { got[st] = (uint32_t)a1; gb[st] = (uint32_t)a2; gms[st] = (uint32_t)a3; stepped = true; }
    }
    if (!stepped) {                                             /* a box older than 0.5.0.10: the total only */
        rep_log(&rep, "speed.up: %lu sent, %lu arrived, %lu bytes in %lu ms (the box counts no steps)", (unsigned long)n, rn, rb, rms);
        result(nm("speed.up"), rn ? 'I' : 'F', "%lu KB/s arrived, %lu of %lu (update the box for steps)", rms ? rb / rms : 0, rn, (unsigned long)n);
        return;
    }
    int clean = -1; uint32_t top = 0; char stl[72]; int sn = 0;
    for (int i = 0; i < ns; i++) {
        uint32_t pc = sent[i] ? got[i] * 100 / sent[i] : 0;
        if (sent[i] && pc >= 98 && !refused[i] && clean == i - 1) clean = i;
        uint32_t kb = gms[i] && got[i] > 1 ? (uint32_t)((uint64_t)gb[i] * (got[i] - 1) / got[i] / gms[i]) : 0;
        if (kb > top) top = kb;
        if (sn < (int)sizeof stl - 12) sn += snprintf(stl + sn, sizeof stl - (size_t)sn, "%s%lu:%lu%%", sn ? " " : "", (unsigned long)(rate[i] / 1024), (unsigned long)pc);
        rep_log(&rep, "speed.up step %d: %lu KB/s offered, %lu sent, %lu refused by KallistiOS, %lu arrived, %lu KB/s as it arrived", i,
                (unsigned long)(rate[i] / 1024), (unsigned long)sent[i], (unsigned long)refused[i], (unsigned long)got[i], (unsigned long)kb);
    }
    if (clean < 0) result(nm("speed.up"), 'F', "lost more than 2%% even at %lu KB/s; top %lu KB/s", (unsigned long)(rate[0] / 1024), (unsigned long)top);
    else result(nm("speed.up"), 'P', "%lu KB/s without loss%s; top %lu KB/s", (unsigned long)(rate[clean] / 1024),
                clean == ns - 1 ? " (the top step)" : "", (unsigned long)top);
    result(nm("speed.upsteps"), 'I', "%s", stl);
}

/* the way's speed: integrity at a steady rate, then down and up in steps */
static void speed_checks(void) {
    /* what KallistiOS threw away on the way in, without a word: a datagram the cable handed over
       (RECV) but dccheck never saw (W5500, 2026-12-15: 3-8 % at 25-600 KB/s with nothing dropped in
       the box or the cable) shows up here as a bad UDP checksum if its bytes were damaged on the wire */
    net_ipv4_stats_t i0 = net_ipv4_get_stats(); net_udp_stats_t u0 = net_udp_get_stats();
    if (want("udp.burst")) line_burst();
    if (want("speed.down")) speed_down();
    if (want("speed.up")) speed_up();
    net_ipv4_stats_t i1 = net_ipv4_get_stats(); net_udp_stats_t u1 = net_udp_get_stats();
    unsigned long ub = u1.pkt_recv_bad_chksum - u0.pkt_recv_bad_chksum, us = u1.pkt_recv_bad_size - u0.pkt_recv_bad_size,
                  un = u1.pkt_recv_no_sock - u0.pkt_recv_no_sock, ib = i1.pkt_recv_bad_chksum - i0.pkt_recv_bad_chksum,
                  isz = i1.pkt_recv_bad_size - i0.pkt_recv_bad_size;
    result(nm("kos.drops"), ub || us || ib || isz ? 'F' : 'P', "KallistiOS dropped: UDP bad checksum %lu, bad size %lu, no socket %lu; IP bad checksum %lu, bad size %lu",
           ub, us, un, ib, isz);
    if (!strcmp(path_name, "serial") || !strcmp(path_name, "speed")) {
        if (!ser_bps) return;
        if (sio_own) {
            result(nm("ser.dcrx"), sio.bad || sr.orun || sr.full ? 'F' : 'P', "own rx: %lu ok, %lu bad; %lu overruns, ring full %lu, top %lu B",
                   (unsigned long)sio.good, (unsigned long)sio.bad, (unsigned long)sr.orun, (unsigned long)sr.full, (unsigned long)sr.top);
            rep_log(&rep, "own serial receiver%s: %lu bytes; the port's FIFO held up to %lu of 16 when the interrupt came; %lu framing/break errors",
                    stag, (unsigned long)sio.bytes, (unsigned long)sr.fifo, (unsigned long)sr.ferr);
            return;
        }
        result(nm("ser.dcrx"), sio.bad || sio.full || sio.paused ? 'F' : 'P', "%lu frames ok, %lu bad FCS; ring full %lu, paused %lu, top %lu B",
               (unsigned long)sio.good, (unsigned long)sio.bad, (unsigned long)sio.full, (unsigned long)sio.paused, (unsigned long)sio.maxcall);
        rep_log(&rep, "serial into the Dreamcast%s: %lu bytes; scheduler %u Hz", stag, (unsigned long)sio.bytes, (unsigned)thd_get_hz());
    }
}

static uint32_t http_data_ms;                    /* the last http(): when its last byte came (from the start) */
static int http(struct in_addr ip, const char *host, const char *method, const char *path, const char *body, size_t bn,
                size_t *bytes, uint32_t *took_ms, int tmo_ms) {
    *bytes = 0; *took_ms = 0; http_data_ms = 0;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(80); sa.sin_addr = ip;
    uint64_t t0 = ms();
    /* nothing here may wait without an end: KallistiOS's blocking send waits for room for good, and a
       report that stalled that way hung the second serial run after box.uplink (2026-12-13) */
    fcntl(s, F_SETFL, O_NONBLOCK);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) { close(s); return -2; }
    char h[320];
    int hn = body ? snprintf(h, sizeof h, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: dccheck\r\nConnection: close\r\n"
                                      "Content-Type: text/plain\r\nContent-Length: %u\r\n\r\n", method, path, host, (unsigned)bn)
                  : snprintf(h, sizeof h, "%s %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: dccheck\r\nConnection: close\r\n\r\n", method, path, host);
    /* the header goes once the connection is up (ENOTCONN while the SYN is out), then the body,
       each piece when there is room; 10 s for the connection, the caller's time for all of it */
    const char *parts[2] = { h, body }; size_t lens[2] = { (size_t)hn, body ? bn : 0 };
    for (int pi = 0; pi < 2; pi++)
        for (size_t o = 0; o < lens[pi]; ) {
            int k = send(s, parts[pi] + o, lens[pi] - o < 1024 ? lens[pi] - o : 1024, MSG_DONTWAIT);
            if (k > 0) { o += (size_t)k; continue; }
            bool wait = k < 0 && (errno == EWOULDBLOCK || errno == EAGAIN || (errno == ENOTCONN && pi == 0 && o == 0));
            uint64_t lim = errno == ENOTCONN ? 10000 : (uint64_t)tmo_ms;
            if (!wait || ms() - t0 > lim) { close(s); return errno == ENOTCONN ? -2 : -3; }
            thd_sleep(10);
        }
    static char b[2048]; int code = 0; char first[64] = "";
    while (ms() - t0 < (uint64_t)tmo_ms) {
        int k = recv(s, b, sizeof b, MSG_DONTWAIT);
        if (k > 0) {
            if (!*bytes) { int m = k < 63 ? k : 63; memcpy(first, b, (size_t)m); first[m] = 0; }
            *bytes += (size_t)k;
            http_data_ms = (uint32_t)(ms() - t0);
        } else if (k == 0) break;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) thd_sleep(5);
        else break;
    }
    *took_ms = (uint32_t)(ms() - t0);
    close(s);
    if (sscanf(first, "HTTP/%*d.%*d %d", &code) != 1) code = 0;
    return code;
}

/* the Quake III master's list: "\xff\xff\xff\xffgetserversResponse" then "\\" + 4 address + 2 port
   bytes per server, "\\EOT" at the end of the last packet; read packet by packet */
static void q3_master(struct in_addr m, int *pk, uint32_t *first, int *servers, uint8_t sv[8][6], int *nsv) {
    *pk = 0; *first = 0; *servers = 0; *nsv = 0;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(27950); sa.sin_addr = m;
    static const char gs[] = "\xff\xff\xff\xffgetservers 68 empty full";
    uint64_t t0 = ms();
    if (sendto(s, gs, sizeof gs - 1, 0, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); return; }
    static uint8_t a[1500];
    static const char hdr[] = "\xff\xff\xff\xffgetserversResponse";
    bool eot = false;
    while (!eot && ms() - t0 < 4000) {
        int k = recvfrom(s, a, sizeof a, MSG_DONTWAIT, NULL, NULL);
        if (k <= 0) { thd_sleep(5); continue; }
        if (!*pk) *first = (uint32_t)(ms() - t0);
        (*pk)++;
        if (k < (int)sizeof hdr - 1 || memcmp(a, hdr, sizeof hdr - 1)) continue;
        for (int p = (int)sizeof hdr - 1; p < k && a[p] == '\\'; p += 7) {
            if (p + 3 < k && !memcmp(a + p + 1, "EOT", 3)) { eot = true; break; }
            if (p + 7 > k) break;
            if (*nsv < 8) memcpy(sv[(*nsv)++], a + p + 1, 6);
            (*servers)++;
        }
    }
    close(s);
}

/* ---------- the network checks (the same for every path) ---------- */
static void net_checks(void) {
    netif_t *n = net_default_dev;
    if (!n || !n->ip_addr[0]) { result("net.addr", 'F', "no address"); return; }
    set_box_ip();
    bool dcnet = n->ip_addr[0] == 192 && n->ip_addr[1] == 168 && n->ip_addr[2] == 98;
    result("net.addr", 'P', "%d.%d.%d.%d gw %d.%d.%d.%d dns %d.%d.%d.%d (%s)", n->ip_addr[0], n->ip_addr[1], n->ip_addr[2], n->ip_addr[3],
           n->gateway[0], n->gateway[1], n->gateway[2], n->gateway[3], n->dns[0], n->dns[1], n->dns[2], n->dns[3],
           dcnet ? "the Dreamcast network: the box maps it to a home address if it has one" : "a home or VPN address");
    if (want("ping.box.56")) ping_test("ping.box.56", 56, 10);
    if (want("ping.box.512")) ping_test("ping.box.512", 512, 5);
    if (want("ping.box.1400")) ping_test("ping.box.1400", 1400, 3);

    /* DNS: the first answer goes upstream, the second comes from the box's cache. A name that
       exists everywhere: whether a game's own names exist depends on the DNS server, not the box */
    static const char *KNOWN = "dreamcast.online";
    struct in_addr m; uint32_t t1 = 0, t2 = 0;
    bool r1 = want("dns") && resolve(KNOWN, &m, &t1);
    result("dns.first", r1 ? 'P' : 'F', "%s: %s in %lu ms", KNOWN, r1 ? inet_ntoa(m) : "no answer", (unsigned long)t1);
    struct in_addr m2; bool r2 = r1 && resolve(KNOWN, &m2, &t2);
    if (r1) result("dns.cached", r2 ? (t2 <= t1 ? 'P' : 'I') : 'F', "again: %s in %lu ms%s", r2 ? inet_ntoa(m2) : "no answer", (unsigned long)t2,
                   r2 && t2 * 2 < t1 ? " (from the cache)" : "");
    struct in_addr x; uint32_t t3 = 0;
    bool r3 = want("dns") && resolve("dccheck-does-not-exist.dreamcast.online", &x, &t3);
    result("dns.nxdomain", r3 ? 'F' : 'P', "%s in %lu ms", r3 ? "got an address for a name that does not exist" : "no such name, as it should", (unsigned long)t3);

    /* Quake III: the master's server list over UDP, then each server's ping (getinfo). Whether
       the master's name exists is up to the DNS server in use (DreamPi's list, Dreamcast Live,
       DCNet): information, not a fault of the box */
    static const char *MASTER = "master.id-q3a.games.sega.net";
    uint32_t tq = 0;
    if (!want("q3")) {}
    else if (resolve(MASTER, &m, &tq)) {
        result("q3.dns", 'P', "%s: %s in %lu ms", MASTER, inet_ntoa(m), (unsigned long)tq);
        int servers = 0, pk = 0; uint8_t sv[8][6]; int nsv = 0; uint32_t first = 0;
        q3_master(m, &pk, &first, &servers, sv, &nsv);
        if (!pk) result("q3.master", 'F', "no answer from the master in 4 s");
        else result("q3.master", 'P', "%d packets, first after %lu ms, %d servers listed", pk, (unsigned long)first, servers);
        int answered = 0; uint32_t best = 0, worst = 0;
        for (int i = 0; i < nsv && i < 4; i++) {
            struct in_addr s; memcpy(&s.s_addr, sv[i], 4);
            int port = sv[i][4] << 8 | sv[i][5];
            static const char gi[] = "\xff\xff\xff\xffgetinfo dccheck";
            uint8_t b[1400]; uint32_t f2 = 0; int p2 = 0;
            if (udp_ask(s, port, gi, sizeof gi - 1, b, sizeof b, 1500, &f2, &p2) > 0) {
                answered++; if (!best || f2 < best) best = f2; if (f2 > worst) worst = f2;
            }
        }
        if (nsv) result("q3.servers", answered ? 'P' : 'F', "%d of %d answered getinfo, %lu..%lu ms", answered, nsv < 4 ? nsv : 4, (unsigned long)best, (unsigned long)worst);
        else result("q3.servers", 'S', "no servers listed to ask");
    } else result("q3.dns", 'I', "%s: not on this DNS server (its list, not the box)", MASTER);

    /* NTP: UDP to the Internet */
    struct in_addr ntp; uint32_t tn = 0;
    if (!want("udp.ntp")) {}
    else if (resolve("pool.ntp.org", &ntp, &tn)) {
        uint8_t q[48] = { 0x1b }, a[96]; uint32_t f = 0; int pk = 0;
        int k = udp_ask(ntp, 123, q, sizeof q, a, sizeof a, 3000, &f, &pk);
        result("udp.ntp", k >= 48 ? 'P' : 'F', k >= 48 ? "answer in %lu ms" : "no answer from %s", k >= 48 ? (unsigned long)f : 0ul, inet_ntoa(ntp));
    } else result("udp.ntp", 'F', "pool.ntp.org: no address");

    /* the line itself, without KallistiOS's TCP: the box sends numbered UDP datagrams as fast as the
       line takes them (burst.c); every one must arrive, byte for byte */
    speed_checks();

    /* HTTP: the box's own page (TCP through the link), then the Internet */
    struct in_addr box; memcpy(&box.s_addr, box_ip, 4);
    for (int i = 0; i < 2 && want("tcp.box"); i++) {
        size_t by = 0; uint32_t tk = 0;
        int c = http(box, "box", "GET", "/", NULL, 0, &by, &tk, 60000);   /* the page is ~29 KB: 20 s over a 14400 modem; cut short, the
                                                                              rest still filled the line during the next tests */
        /* over the serial cable the page takes ~4 s (11 KB/s at 115200). The 26-60 s runs on
           2026-12-12 had every byte: what came late may be the data or only the close (the box's FIN),
           so both are timed: the data decides pass or fail, a late close is said. */
        uint32_t td = http_data_ms;
        /* KallistiOS's own TCP (no official game uses it): slow is information, udp.burst judges the line */
        bool slow = c == 200 && !strcmp(path_name, "serial") && td > 15000;
        bool late_close = c == 200 && tk > td + 2000;
        result("tcp.box", c != 200 ? 'F' : slow ? 'I' : 'P', "page: HTTP %d, %u bytes in %lu ms = %lu KB/s%s%s", c, (unsigned)by,
               (unsigned long)td, (unsigned long)(td ? by / td : 0), slow ? " (slow in KallistiOS's TCP)" : "",
               late_close ? "; the close came late" : "");
        if (late_close) result("tcp.close", 'I', "the box's close (FIN) reached the program %lu ms after the last byte", (unsigned long)(tk - td));
    }
    struct in_addr web; uint32_t tw = 0;
    if (!want("tcp.internet")) {}
    else if (resolve("dreamcast.online", &web, &tw)) {
        size_t by = 0; uint32_t tk = 0;
        int c = http(web, "dreamcast.online", "GET", "/", NULL, 0, &by, &tk, 20000);
        result("tcp.internet", c > 0 ? 'P' : 'F', "dreamcast.online: HTTP %d, %u bytes in %lu ms", c, (unsigned)by, (unsigned long)tk);
    } else result("tcp.internet", 'F', "dreamcast.online: no address");

    /* the box's own Internet (speedtest.c): the other half of the way to a game server */
    if (want("box.uplink")) {
        static uint8_t ub[256]; size_t ul = 0;
        progress("box uplink: measuring (about 15 s)...");
        int c = http_get_buf(box, "/api/speedtest?run=1", ub, sizeof ub - 1, &ul, 90000, false);
        ub[ul] = 0;
        rep_log(&rep, "box.uplink: HTTP %d: %s", c, (char *)ub);
        const char *p = !strncmp((char *)ub, "speed test ", 11) ? (char *)ub + 11 : (char *)ub;
        result("box.uplink", c == 200 && ul ? (strstr(p, "failed") ? 'F' : 'I') : 'F', "%s",
               c == 200 && ul ? p : "the box did not answer (older than 0.5.0.8?)");
    }
}

/* ---------- the paths ---------- */
static bool loaded_serial(void) { return dcload_type == DCLOAD_TYPE_SER; }

static bool path_serial(void) {
    if (loaded_serial()) { result("ser", 'S', "started through dcload-serial: the serial port is taken; start from a disc or SD"); return false; }
    show(C_DIM, "serial: AT to the box at several rates...");
    bool any = false;
    /* 230400 is 260417 on the Dreamcast, then the fastest SCIF rates up to 1562500 and straight back */
    static const int rates[] = { 115200, 57600, 230400, 520833, 781250, 1562500, 115200 };
    /* with a plan that does not ask for ser.at, only the first rate (the call needs it) */
    unsigned nr = want("ser.at") ? sizeof rates / sizeof rates[0] : 1;
    for (unsigned i = 0; i < nr; i++) any |= at_rate(rates[i]);
    if (!any) { result("ser.dial", 'S', "the box never answered AT: is PPP over the cable on (page), the cable linked?"); return false; }
    char got[96];
    int d = at("ATDT1111111", "CONNECT", 10000, got, sizeof got);
    result("ser.dial", d == 1 ? 'P' : 'F', "%.60s", got[0] ? got : "no answer");
    if (d != 1) return false;
    /* each step on the screen: the last field run stopped somewhere after CONNECT with the
       Dreamcast sending nothing at all */
    show(C_DIM, "ppp: starting (libppp)");
    int pi = ppp_init();
    if (pi < 0) show(C_WARN, "ppp: ppp_init says %d (already started?)", pi);
    if (ppp_scif_init(115200) < 0) { result("ppp", 'F', "ppp_scif_init failed"); return false; }
    ser_bps = 115200;
    ppp_set_login("dream", "cast");
    show(C_DIM, "ppp: calling (the box should see an LCP request within a second; up to ~30 s)");
    uint64_t t0 = ms();
    int c = ppp_connect();
    result("ppp.connect", c == 0 ? 'P' : 'F', "%s after %lu ms", c == 0 ? "up" : "failed", (unsigned long)(ms() - t0));
    if (c != 0) return false;
    net_init(0);                          /* after the call: the PPP interface has its address (no DHCP) */
    return true;
}
/* libppp's ppp_shutdown() leaves its reader thread running: the thread only ends in phase DEAD,
   and the shutdown neither sets it nor tells the other side ("XXXX: Do real cleanup", KOS 2.3).
   The thread then kept reading the serial port, so the next run on the same start never saw the
   box's OK (2026-12-11: runs 2 and 3 failed at ser.at, the third hung), and the box only hung up
   164 s later. So: DEAD first (the thread ends), then on the serial line an LCP Terminate-Request,
   as a PPP peer hangs up, then the library's own shutdown. */
extern int _ppp_enter_phase(int phase);                 /* libppp, ppp_internal.h */
#ifndef PPP_PHASE_DEAD
#define PPP_PHASE_DEAD 0x01                             /* ppp/ppp.h (the host syntax check has no libppp) */
#endif
static void ppp_hangup(bool serial) {
    _ppp_enter_phase(PPP_PHASE_DEAD);
    thd_sleep(300);                                      /* the reader thread sees it and returns */
    if (serial) {
        const uint8_t body[] = { 0xFF, 0x03, 0xC0, 0x21, 0x05, 0x7E, 0x00, 0x04 };   /* LCP Terminate-Request id 0x7E */
        uint16_t f = 0xFFFF;
        for (size_t i = 0; i < sizeof body; i++) { f ^= body[i]; for (int k = 0; k < 8; k++) f = (f & 1) ? (uint16_t)((f >> 1) ^ 0x8408) : (uint16_t)(f >> 1); }
        f ^= 0xFFFF;
        uint8_t fr[2 + 2 * (sizeof body + 2)]; size_t n = 0;
        fr[n++] = 0x7E;
        for (size_t i = 0; i < sizeof body + 2; i++) {
            uint8_t c = i < sizeof body ? body[i] : i == sizeof body ? (uint8_t)f : (uint8_t)(f >> 8);
            if (c < 0x20 || c == 0x7D || c == 0x7E) { fr[n++] = 0x7D; fr[n++] = c ^ 0x20; } else fr[n++] = c;
        }
        fr[n++] = 0x7E;
        for (size_t i = 0; i < n; i++) scif_write(fr[i]);
        scif_flush();
        thd_sleep(200);
        while (scif_read() != -1) {}                     /* the box's Terminate-Ack */
    }
    ppp_shutdown();
}
/* the box on Ethernet: the gateway, except when DCNet gave the address (the network switch on the page):
   the gateway is DCNet's then, and the box answers at its own 192.168.98.1 all the same */
static void eth_box(const netif_t *n, uint8_t ip[4]) {
    static const uint8_t own[4] = { 192, 168, 98, 1 };
    memcpy(ip, n->gateway, 4);
    if (!memcmp(n->ip_addr, own, 3) || !memcmp(n->gateway, own, 4)) return;
    for (int i = 0; i < 3; i++) if (ping_once(own, 700)) { memcpy(ip, own, 4); return; }
}
/* the box's address for the tests: its DNS address on the way (the box), else the gateway */
static void set_box_ip(void) {
    netif_t *n = net_default_dev;
    if (!n) return;
    if (n->name && (!strcmp(n->name, "w5500") || !strcmp(n->name, "bba"))) eth_box(n, box_ip);
    else memcpy(box_ip, n->dns[0] ? n->dns : n->gateway, 4);
}
/* a call at `rate` from a quiet line (no call up): AT until the cable follows, dial, PPP at that rate */
static const char *rate_tag(int rate) {
    static char t[8];
    if (rate >= 1000000) snprintf(t, sizeof t, "@%d.%dM", rate / 1000000, rate / 100000 % 10);
    else snprintf(t, sizeof t, "@%dk", (rate + 500) / 1000);
    return t;
}
/* libppp's serial device (ppp_scif.c), counted: every byte the Dreamcast takes from KallistiOS's serial
   ring, every PPP frame checked (FCS-16) before libppp sees it, and how full the ring was. The ring is
   1 KB (scif.c); at 1562500 it fills in 6.5 ms, and KallistiOS switches threads only 100 times a second
   (THD_SCHED_HZ): a thread that holds the CPU for a timeslice lets it overflow. When nearly full,
   KallistiOS sets SCSPTR2 to 0x20 (its "pause"), which the cable cannot see (it drives that line low
   itself): a read that finds it set, or 1 KB at once, means the ring was full. Session 7: 13 of 48
   datagrams lost at 1562500 that the box had sent. */
#ifndef PPP_TX_END_OF_PKT
#define PPP_TX_END_OF_PKT 1
#endif
static void sio_byte(uint8_t c) {
    if (c == 0x7E) {
        if (sio.n >= 4) { if (sio.fcs == 0xF0B8) sio.good++; else sio.bad++; }
        sio.fcs = 0xFFFF; sio.n = 0; sio.esc = false; return;
    }
    if (c == 0x7D) { sio.esc = true; return; }
    if (sio.esc) { c ^= 0x20; sio.esc = false; }
    uint16_t f = sio.fcs ^ c;
    for (int k = 0; k < 8; k++) f = (f & 1) ? (uint16_t)((f >> 1) ^ 0x8408) : (uint16_t)(f >> 1);
    sio.fcs = f; sio.n++;
}
/* dccheck's own receiver (sio_own), to tell KallistiOS's driver from the line. KallistiOS's scif.c counts
   its ring with rb_cnt++ in the interrupt and an unprotected rb_cnt-- in the reader (in dccheck's own
   binary a dozen instructions lie between the load and the store): an interrupt in between makes the
   bytes it added disappear from the count, and they stay in the ring until later ones push them out.
   That is the line test's last datagram, alone missing at 520833 and 781250 (sessions 5, 6), never at
   115200 (2026-12-22). Here the interrupt owns the head and the reader the tail, nothing is shared;
   8 KB, 52 ms at 1562500. The port's own 16-byte FIFO lasts 77 us from its 4-byte trigger at 1562500:
   an interrupt kept waiting longer loses bytes in the hardware, counted here. */
#define SR_N 8192u
static uint8_t sr_buf[SR_N]; static volatile uint32_t sr_head, sr_tail;
static void sr_irq(irq_t code, irq_context_t *cx, void *d) {
    (void)code; (void)cx; (void)d;
    volatile uint8_t *rdr = (volatile uint8_t *)0xFFE80014;
    volatile uint16_t *fsr = (volatile uint16_t *)0xFFE80010, *fdr = (volatile uint16_t *)0xFFE8001C, *lsr = (volatile uint16_t *)0xFFE80024;
    uint32_t h = sr_head, lv = *fdr & 0x1F;
    if (lv > sr.fifo) sr.fifo = lv;
    while (*fdr & 0x1F) {
        uint8_t c = *rdr;
        if (h - sr_tail < SR_N) sr_buf[h++ % SR_N] = c; else sr.full++;
    }
    sr_head = h;
    if (h - sr_tail > sr.top) sr.top = h - sr_tail;
    if (*lsr & 1) { sr.orun++; *lsr = 0; }          /* overrun: the port stops receiving until this is cleared */
    if (*fsr & 0x9C) sr.ferr++;
    *fsr &= (uint16_t)~0x9F;                       /* ER BRK FER PER RDF DR: read as 1, then written 0 */
}
static void sr_start(void) {                       /* after ppp_scif_init: port set up, KallistiOS's handlers hooked */
    irq_mask_t m = irq_disable();
    sr_head = sr_tail = 0; sr.orun = sr.ferr = sr.full = sr.top = sr.fifo = 0;
    irq_set_handler(EXC_SCIF_ERI, sr_irq, NULL);
    irq_set_handler(EXC_SCIF_BRI, sr_irq, NULL);
    irq_set_handler(EXC_SCIF_RXI, sr_irq, NULL);
    irq_restore(m);
}
static int sr_read(void) {
    uint32_t t = sr_tail;
    if (t == sr_head) return -1;
    uint8_t c = sr_buf[t % SR_N];
    sr_tail = t + 1;
    return c;
}
static int sio_init(ppp_device_t *self) { (void)self; return 0; }
static int sio_shutdown(ppp_device_t *self) { (void)self; return scif_shutdown(); }
static int sio_tx(ppp_device_t *self, const uint8_t *data, size_t len, uint32_t flags) {
    (void)self;
    for (size_t i = 0; i < len; i++) scif_write(data[i]);
    if (flags & PPP_TX_END_OF_PKT) scif_flush();
    return 0;
}
static const uint8_t *sio_rx(ppp_device_t *self, ssize_t *out_len) {
    static uint8_t rb[1024];
    (void)self;
    if (*(volatile uint16_t *)0xFFE80020 & 0x20) sio.paused++;
    ssize_t cnt = 0; int rc;
    while (cnt < 1024 && (rc = sio_own ? sr_read() : scif_read()) != -1) rb[cnt++] = (uint8_t)rc;
    *out_len = cnt;
    if (!cnt) return NULL;
    sio.bytes += (uint32_t)cnt;
    if ((uint32_t)cnt > sio.maxcall) sio.maxcall = (uint32_t)cnt;
    if (cnt >= 992) sio.full++;
    for (ssize_t i = 0; i < cnt; i++) sio_byte(rb[i]);
    return rb;
}
static ppp_device_t sio_dev = { "scif", "dccheck: the serial port, counted", 0, 0, NULL, sio_init, sio_init, sio_shutdown, sio_tx, sio_rx };
static bool ser_call(int rate) {
    char got[96];
    ser_open(rate);
    uint64_t t0 = ms(); bool ok = false;
    while (!ok && ms() - t0 < 8000) ok = at("AT", "OK", 400, got, sizeof got) == 1;
    char tn[24]; snprintf(tn, sizeof tn, "ser.call%s", rate_tag(rate));
    if (!ok) { result(tn, 'F', "%d baud: no OK in 8 s", rate); return false; }
    uint32_t t_at = (uint32_t)(ms() - t0);
    if (at("ATDT1111111", "CONNECT", 10000, got, sizeof got) != 1) { result(tn, 'F', "%d baud: no CONNECT (%.40s)", rate, got); return false; }
    ppp_init();
    if (ppp_scif_init(rate) < 0) { result(tn, 'F', "%d baud: ppp_scif_init failed", rate); return false; }
    memset(&sio, 0, sizeof sio); sio.fcs = 0xFFFF;
    ppp_set_device(&sio_dev);                      /* the same device, counted */
    if (sio_own) sr_start();
    ppp_set_login(ser_user, ser_pass);
    uint64_t t1 = ms();
    int c = ppp_connect();
    if (c != 0) { result(tn, 'F', "%d baud: PPP failed after %lu ms", rate, (unsigned long)(ms() - t1)); ppp_hangup(true); return false; }
    net_init(0);
    ser_bps = rate;
    set_box_ip();
    result(tn, 'P', "%d baud: AT in %lu ms, PPP up in %lu ms", rate, (unsigned long)t_at, (unsigned long)(ms() - t1));
    return true;
}
/* the serial line's speed at each rate: a call each, the line test and the speed down and up */
static int ser_speed_ladder(const int *rates, int n, bool keep_last, bool *up) {
    int best = 0;
    *up = false;
    for (int i = 0; i < n; i++) {
        show(C_DIM, "serial at %d baud: call, line test, speed down and up...", rates[i]);
        snprintf(stag, sizeof stag, "%s%s", rate_tag(rates[i]), stag_sfx);
        if (ser_call(rates[i])) {
            int f0 = rep.fail;
            speed_checks();
            if (rep.fail == f0) best = rates[i];
            if (keep_last && i == n - 1) *up = true;       /* the report goes out on it */
            else { ppp_hangup(true); net_shutdown(); }
        }
        stag[0] = 0;
    }
    return best;
}
static void ser_speed_summary(int best, int top) {
    if (best == top) result("ser.fastest", 'P', "every rate up to %d baud carried its tests without loss", top);
    else if (best) result("ser.fastest", 'F', "%d baud was the fastest without a failed test (the top is %d)", best, top);
    else result("ser.fastest", 'F', "no rate passed all its tests");
}

/* ---------- the speed menu: each way's speed on its own, or all of them ---------- */
enum { SP_SER = 1, SP_W55 = 2, SP_MDM = 4, SP_BBA = 8 };
static unsigned sp_left_up;                        /* the way still up after the speed menu (for the end of the run) */
static bool path_w5500(void); static bool path_bba(void); static bool path_modem(void); static void w5500_off(void);
static unsigned speed_ask(void) {
    {   static const char *const pi[] = { "A Serial", "B W5500", "X Modem", "Y BBA", "St All" };
        vm_menu("SPEED", pi, 5); }
    show(C_TXT, "Speed: which way?");
    show(C_TXT, " A  serial cable: a call at each rate up to 1562500");
    show(C_TXT, " B  W5500 over the cable");
    show(C_TXT, " X  Dreamcast modem -> USB modem on the box");
    show(C_TXT, " Y  broadband adapter -> the box's wired port");
    show(C_TXT, " Start  all of them in a row");
    uint32_t k = wait_button(CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START);
    return k & CONT_A ? SP_SER : k & CONT_B ? SP_W55 : k & CONT_X ? SP_MDM : k & CONT_Y ? SP_BBA : SP_SER | SP_W55 | SP_MDM | SP_BBA;
}
static void speed_run(unsigned what) {
    bool all = (what & (what - 1)) != 0;
    rep_log(&rep, "speed test: %s", all ? "all" : what == SP_SER ? "serial" : what == SP_W55 ? "w5500" : what == SP_MDM ? "modem" : "bba");
    unsigned up = 0;                                /* the way up now */
    if (what & SP_SER) {
        if (loaded_serial()) result("ser", 'S', "started through dcload-serial: the serial port is taken");
        else {
            static const int rates[] = { 115200, 230400, 520833, 781250, 1562500 };
            path_name = "serial";
            bool last = what == SP_SER, isup = false;
            if (sp_rate) {
                /* the plan's "speed serial <rate>": that rate only, with KallistiOS's receiver as it is,
                   then with dccheck's own (sr_irq): what is lost only in the first is KallistiOS's
                   driver; overruns in the second are interrupts kept waiting on the Dreamcast; lost in
                   both without overruns is the line or the cable */
                int one[1] = { sp_rate };
                ser_speed_ladder(one, 1, false, &isup);
                sio_own = true; stag_sfx = "f";
                ser_speed_ladder(one, 1, last, &isup);
                sio_own = false; stag_sfx = "";
            } else {
                int best = ser_speed_ladder(rates, 5, last, &isup);
                ser_speed_summary(best, 1562500);
            }
            if (isup) up = SP_SER;
        }
    }
    /* the others one after another; each goes down before the next, the last stays up for the report */
    static const unsigned order[] = { SP_MDM, SP_BBA, SP_W55 };
    for (int i = 0; i < 3; i++) {
        unsigned w = order[i];
        if (!(what & w)) continue;
        path_name = w == SP_MDM ? "modem" : w == SP_BBA ? "bba" : "w5500";
        snprintf(stag, sizeof stag, "%s", !all ? "" : w == SP_MDM ? "@mdm" : w == SP_BBA ? "@bba" : "@w55");
        show(C_DIM, "%s: speed...", path_name);
        bool ok = w == SP_MDM ? path_modem() : w == SP_BBA ? path_bba() : path_w5500();
        if (ok) { set_box_ip(); speed_checks(); }
        stag[0] = 0;
        bool later = false;
        for (int j = i + 1; j < 3; j++) if (what & order[j]) later = true;
        if (ok && !later) { up = w; break; }
        if (w == SP_MDM) { if (ok) ppp_hangup(false); net_shutdown(); }
        else if (w == SP_BBA) { net_shutdown(); if (ok) bba_shutdown(); }
        else { net_shutdown(); w5500_off(); }
    }
    if (up) send_report("speed");
    else result("net", 'S', "no way is up at the end: the report is on the screen (QR code) only");
    sp_left_up = up;
}
/* The Dreamcast's modem as libppp's device, as KallistiOS's own (ppp_modem.c) but bounded and counted:
   KallistiOS's tx loops for ever when the modem takes no bytes, holding libppp's lock, so nothing could
   end the call (0.5.0.17: the step hung after CONNECT 33600 and the box saw no byte from the Dreamcast). */
static struct { uint32_t tx, rx, stalls; } mio;
static int mio_init(ppp_device_t *self) { (void)self; return 0; }
static int mio_shutdown(ppp_device_t *self) {
    (void)self;
    if (modem_is_connected()) modem_disconnect();
    modem_shutdown();
    return 0;
}
static int mio_tx(ppp_device_t *self, const uint8_t *data, size_t len, uint32_t flags) {
    (void)self; (void)flags;
    size_t done = 0; uint64_t t = ms();
    while (done < len) {
        if (!modem_is_connected()) { mio.tx += done; return -1; }
        int w = modem_write_data((unsigned char *)data + done, (int)(len - done));
        if (w > 0) { done += (size_t)w; t = ms(); continue; }
        if (ms() - t > 1000) { mio.stalls++; mio.tx += done; return -1; }   /* the modem took nothing for 1 s */
        thd_pass();
    }
    mio.tx += done;
    return 0;
}
static const uint8_t *mio_rx(ppp_device_t *self, ssize_t *out_len) {
    static uint8_t rb[1024];
    (void)self;
    int n = modem_read_data(rb, sizeof rb);
    *out_len = n > 0 ? n : 0;
    if (n <= 0) return NULL;
    mio.rx += (uint32_t)n;
    return rb;
}
static ppp_device_t mio_dev = { "modem", "dccheck: the modem, bounded", 0, 0, NULL,
                                mio_init, mio_init, mio_shutdown, mio_tx, mio_rx };
/* ends a ppp_connect that never finishes: libppp's own wait has no time limit */
static volatile bool ppp_wd_armed; static volatile uint32_t ppp_wd_ms; static volatile bool ppp_wd_fired;
static void *ppp_watchdog(void *a) {
    (void)a; uint64_t t0 = ms();
    while (ppp_wd_armed && ms() - t0 < ppp_wd_ms) thd_sleep(100);
    if (ppp_wd_armed) { ppp_wd_fired = true; _ppp_enter_phase(PPP_PHASE_DEAD); }
    return NULL;
}
/* The modem's registers (dc/modem's MDP, 8 bits each): read by this program only, its set-up stays KallistiOS's. */
#define MREG(x)   (0xA0600400u + (x) * 4u)
#define MR(x)     g2_read_8(MREG(x))
/* Dialling, one key at a time. KallistiOS's modem_dial (2026-10) switches the "buffer empty" interrupt on
   BEFORE it writes the first key: the buffer is empty, so the interrupt writes the second key at once and the
   first one goes over it (a key lost at the start of every number, seen in every KallistiOS program), and a
   two-digit number never sends its second key ("length > 1" after the first was taken out). Here no
   interrupt: a key is written when the modem says its buffer is empty. false = the modem did not take one. */
static bool mdm_keys(const char *num) {
    for (const char *c = num; *c; c++) {
        if (*c < '0' || *c > '9') return false;
        uint64_t t = ms();
        while (!(MR(0x1E) & 0x08)) { if (ms() - t > 1000) return false; thd_sleep(1); }      /* TDBE */
        g2_write_8(MREG(0x10), (uint8_t)(*c - '0'));
        thd_sleep(2);                                  /* TDBE falls a little after the write */
    }
    return true;
}
/* what the Dreamcast's modem says about its transmitter: RTS, CTS, carrier, and room in its 128-byte send
   buffer. "send buffer full" with nothing arriving at the box = the modem never sent; "room" = it did send */
static void mdm_state(const char *tag, const char *when) {
    uint8_t r8 = MR(0x08), rf = MR(0x0F), rd = MR(0x0D);
    char nm[20]; snprintf(nm, sizeof nm, "mdm.%s%s", when, tag);
    result(nm, 'I', "RTS %d CTS %d carrier %d async %d, send buffer %s, mode %02x", r8 & 1, (rf >> 5) & 1, (rf >> 7) & 1,
           (r8 >> 7) & 1, (rd & 2) ? "has room" : "FULL", MR(0x12));
}
static int mdm_dial(const char *num, bool own, int *rate) {
    if (!modem_init()) return -1;
    modem_set_mode(MODEM_MODE_REMOTE, MODEM_SPEED_V8_AUTO);
    if (modem_wait_dialtone(5000)) { modem_shutdown(); return -2; }
    thd_sleep(300);
    if (!(own ? mdm_keys(num) : modem_dial(num) != 0)) { modem_shutdown(); return -3; }
    uint64_t t = ms();
    while (ms() - t < 60000 && modem_is_connecting()) thd_pass();
    if (!modem_is_connected()) { modem_shutdown(); return -4; }
    *rate = (int)modem_get_connection_rate();
    return 0;
}
/* one call: dial, PPP over it (a watchdog ends a ppp_connect that never finishes), byte counts.
   Sessions 4-7: connected, the Dreamcast's modem took 451 bytes, the box's got none (the 14 it counted were
   its own modem's NO CARRIER); the same calls worked on 2026-12-16. The Dreamcast's modem says "connected"
   6-7 s before the box's: until then the box's modem still asks for error correction, which KallistiOS's
   modem does not do, and PPP's first bytes (7E, the flag of the error correction's frames too) came in the
   middle of it. quiet: nothing is sent for that long. */
static bool mdm_call(const char *tag, bool own, int quiet_s) {
    char nm[20];
    ppp_init();
    int rate = 0; uint64_t t0 = ms();
    int e = mdm_dial("1234567", own, &rate);            /* seven different keys: the box logs which ones it heard */
    snprintf(nm, sizeof nm, "modem.dial%s", tag);
    if (e == 0) result(nm, 'P', "connected at %d bps after %lu ms (%s dialling)", rate, (unsigned long)(ms() - t0), own ? "own" : "KallistiOS's");
    else result(nm, 'F', "no connection (%s) after %lu ms", e == -2 ? "no dial tone" : e == -3 ? "dial failed" : e == -4 ? "no carrier in 60 s" : "modem init",
                (unsigned long)(ms() - t0));
    if (e != 0) { ppp_shutdown(); return false; }
    mdm_state(tag, "up");
    if (quiet_s) {
        show(C_DIM, "modem: quiet for %d s (the box's modem finishes its set-up)...", quiet_s);
        for (int i = 0; i < quiet_s * 10 && modem_is_connected(); i++) thd_sleep(100);
    }
    memset(&mio, 0, sizeof mio);
    ppp_set_device(&mio_dev);
    ppp_set_login("dream", "cast");
    show(C_DIM, "modem: PPP over the call (up to 45 s)...");
    t0 = ms();
    ppp_wd_ms = 45000; ppp_wd_fired = false; ppp_wd_armed = true;
    kthread_t *wd = thd_create(0, ppp_watchdog, NULL);
    int c = ppp_connect();
    ppp_wd_armed = false;
    if (wd) thd_join(wd, NULL);
    snprintf(nm, sizeof nm, "ppp.connect%s", tag);
    result(nm, c == 0 ? 'P' : 'F', "%s after %lu ms%s", c == 0 ? "up" : "failed", (unsigned long)(ms() - t0),
           ppp_wd_fired ? " (no answer in 45 s)" : "");
    mdm_state(tag, "ppp");
    snprintf(nm, sizeof nm, "modem.data%s", tag);
    result(nm, c == 0 ? 'I' : 'F', "sent %lu bytes, got %lu, %lu stalls of 1 s; carrier %s",
           (unsigned long)mio.tx, (unsigned long)mio.rx, (unsigned long)mio.stalls, modem_is_connected() ? "on" : "lost");
    if (c != 0) {
        _ppp_enter_phase(PPP_PHASE_DEAD);
        thd_sleep(300);
        mio_shutdown(&mio_dev);                    /* hang up, so the box's modem sees the call end now */
        ppp_shutdown();
        return false;
    }
    net_init(0);
    return true;
}
static bool path_modem(void) {
    ser_bps = 33600;
    show(C_DIM, "modem: dialling the box's USB modem...");
    if (!modem_init()) { result("modem", 'S', "no modem in this Dreamcast"); return false; }
    if (mdm_call("", true, 10)) return true;
    /* the box answers the call after one that brought nothing without error correction; dialled and started as
       every KallistiOS program does, so this one says whether those work now */
    show(C_DIM, "modem: again, as KallistiOS programs do...");
    thd_sleep(8000);                               /* the box hangs up and gives a dial tone again */
    return mdm_call("@kos", false, 0);
}
/* KallistiOS keeps net_default_dev after the device behind it is gone (ppp_shutdown unregisters the PPP
   interface but leaves it the default), and net_dev_init only picks one when there is none: a W5500 or
   BBA brought up after a call asked DHCP on the dead PPP link and never sent a byte (session 6: the
   modem step's report was lost). Every fresh start of the network forgets a default that is no longer registered. */
static int net_fresh(void) {
    if (net_default_dev && !(net_default_dev->flags & NETIF_REGISTERED)) net_set_default(NULL);
    return net_init(0);
}
static bool path_dhcp(const char *what) {
    uint64_t t0 = ms();
    int r = net_fresh();                  /* DHCP from the box, up to 60 s */
    netif_t *n = net_default_dev;
    bool ok = r == 0 && n && n->ip_addr[0];
    result("dhcp", ok ? 'P' : 'F', "%s: %s after %lu ms", what, ok ? "address" : "no address", (unsigned long)(ms() - t0));
    return ok;
}
static bool path_w5500(void) {
    if (loaded_serial()) { result("w5500", 'S', "started through dcload-serial: the serial port is taken"); return false; }
    show(C_DIM, "W5500 over the cable: looking...");
    if (w5500_adapter_init(NULL, true) < 0) { result("w5500.found", 'F', "no W5500 answered on the serial port"); return false; }
    result("w5500.found", 'P', "the cable answers as a W5500");
    return path_dhcp("W5500");
}
static bool path_bba(void) {
    if (dcload_type == DCLOAD_TYPE_IP) { result("bba", 'S', "started through dcload-ip: the adapter is taken"); return false; }
    show(C_DIM, "broadband adapter: looking...");
    if (bba_init() < 0) { result("bba.found", 'S', "no broadband adapter"); return false; }
    result("bba.found", 'P', "broadband adapter found");
    return path_dhcp("BBA");
}

/* KallistiOS keeps the W5500 in its device list after w5500_adapter_shutdown: the next net_init
   (a serial or modem call) probed it again, which turned the serial port into SPI mode and ended
   the call at once ("the Dreamcast's port is in SPI mode"), and a later W5500 run could not
   register it again. Take it out of the list too. */
static void w5500_off(void) {
    w5500_adapter_shutdown();
    for (netif_t *c = LIST_FIRST(&net_if_list), *nx; c; c = nx) {
        nx = LIST_NEXT(c, if_list);
        if (c->name && !strcmp(c->name, "w5500") && (c->flags & NETIF_REGISTERED)) net_unreg_device(c);
    }
}

/* ---------- a newer dccheck over the W5500 ----------
   At start: the box (dcprog.c) says which dccheck the newest test build has; when it is not this
   one, A fetches its raw program through the box and starts it in place of this one, so a new
   test needs no new disc image. Hold B at start to skip the look. */
static void progress(const char *fmt, ...) {                 /* rewrites the last screen line */
    char t[160]; va_list a; va_start(a, fmt); vsnprintf(t, sizeof t, fmt, a); va_end(a);
    snprintf(con[ROWS - 1], COLS + 1, "%.*s", COLS, t); conc[ROWS - 1] = C_DIM;
    redraw();
    vm_line(t);
}
/* GET into buf: the HTTP status (<= 0: no connection/answer), *len the body's bytes */
static int http_get_buf(struct in_addr ip, const char *path, uint8_t *buf, size_t cap, size_t *len, int tmo_ms, bool prog) {
    *len = 0;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(80); sa.sin_addr = ip;
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) { close(s); return -2; }
    char h[200];
    int hn = snprintf(h, sizeof h, "GET %s HTTP/1.0\r\nHost: box\r\nUser-Agent: dccheck\r\nConnection: close\r\n\r\n", path);
    if (send(s, h, (size_t)hn, 0) != hn) { close(s); return -3; }
    static char hd[1024]; size_t hl = 0; bool body = false; int code = 0; long clen = -1;
    uint64_t t0 = ms(), shown = 0;
    static uint8_t b[2048];
    while (ms() - t0 < (uint64_t)tmo_ms) {
        int k = recv(s, b, sizeof b, MSG_DONTWAIT);
        if (k == 0) break;
        if (k < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) { thd_sleep(2); continue; } break; }
        int o = 0;
        if (!body) {
            while (o < k && hl < sizeof hd - 1) {
                hd[hl++] = (char)b[o++]; hd[hl] = 0;
                if (hl >= 4 && !memcmp(hd + hl - 4, "\r\n\r\n", 4)) { body = true; break; }
            }
            if (!body) { if (hl >= sizeof hd - 1) break; continue; }
            if (sscanf(hd, "HTTP/%*d.%*d %d", &code) != 1) code = 0;
            const char *cl = strstr(hd, "Content-Length:");
            if (!cl) cl = strstr(hd, "content-length:");
            if (cl) clen = atol(cl + 15);
        }
        size_t m = (size_t)(k - o);
        if (*len + m > cap) { close(s); return -4; }
        memcpy(buf + *len, b + o, m); *len += m;
        if (prog && ms() - shown > 300) {
            shown = ms();
            uint64_t dt = ms() - t0 ? ms() - t0 : 1;
            if (clen > 0) progress("downloading: %u of %ld KB, %lu KB/s", (unsigned)(*len / 1024), clen / 1024, (unsigned long)(*len / dt));
            else progress("downloading: %u KB", (unsigned)(*len / 1024));
        }
        if (clen >= 0 && (long)*len >= clen) break;
    }
    close(s);
    if (clen >= 0 && (long)*len != clen) return -5;           /* cut short */
    return code;
}
static void self_update(void) {
    if (loaded_serial()) return;
    show(C_DIM, "Newer dccheck? Asking the box over the W5500 (hold B to skip)");
    thd_sleep(300);
    if (buttons() & CONT_B) { show(C_DIM, "skipped"); return; }
    if (w5500_adapter_init(NULL, true) < 0) { show(C_DIM, "no W5500 answered: staying with this dccheck"); return; }
    uint8_t *img = NULL;
    netif_t *n;
    if (net_fresh() != 0 || !(n = net_default_dev) || !n->ip_addr[0]) { show(C_DIM, "no address from the box: staying with this dccheck"); goto down; }
    struct in_addr box; uint8_t bi[4]; eth_box(n, bi); memcpy(&box.s_addr, bi, 4);
    plan_fetch(box);                                     /* the automatic test run's plan, and whether it is armed */
    char t[200]; size_t len = 0;
    int c = http_get_buf(box, "/api/dccheck", (uint8_t *)t, sizeof t - 1, &len, 30000, false);
    t[len] = 0;
    char ver[48] = "";
    if (c != 200 || sscanf(t, "version %47s", ver) != 1) {
        char *nl = strchr(t, '\n'); if (nl) *nl = 0;
        show(C_DIM, "%.50s", c == 200 ? t : "the box has no dccheck download (older firmware?)");
        goto down;
    }
    if (!strcmp(ver, DCC_BUILD)) { show(C_OK, "this is the newest dccheck (%s)", ver); goto down; }
    show(C_WARN, "dccheck %s is the newest test build (this is %s)", ver, DCC_BUILD);
    if (plan_armed) show(C_TXT, "the automatic test run is armed: taking it");
    else {
        show(C_TXT, " A  download and start it     B  keep this one");
        {   static const char *const ui[] = { "A Download", "B Keep this" };
            vm_menu("NEW DCCHECK", ui, 2); }
        if (!(wait_button(CONT_A | CONT_B) & CONT_A)) goto down;
    }
    const size_t cap = 2u * 1024u * 1024u;
    img = memalign(32, cap);
    if (!img) { show(C_BAD, "no memory for the download"); goto down; }
    show(C_DIM, "downloading...");
    uint64_t t0 = ms();
    c = http_get_buf(box, "/api/dccheck.bin", img, cap - 4, &len, 180000, true);
    if (c != 200 || len < 4096) { show(C_BAD, "download failed (%d, %u bytes): staying with this dccheck", c, (unsigned)len); goto down; }
    show(C_OK, "got %u KB in %lu ms; starting dccheck %s", (unsigned)(len / 1024), (unsigned long)(ms() - t0), ver);
    thd_sleep(800);
    net_shutdown();
    w5500_off();
    memset(img + len, 0, 4);
    arch_exec(img, (uint32_t)((len + 3) & ~3u));               /* does not come back */
down:
    if (img) free(img);
    net_shutdown();
    w5500_off();
    memset(box_ip, 0, sizeof box_ip);
}

/* ---------- the report ---------- */
static char full[REP_LOG_MAX + 4096];
static bool report_sent;
static void send_report(const char *sec) {
    if (!net_default_dev || !net_default_dev->ip_addr[0]) return;
    size_t n = rep_full(&rep, full, sizeof full);
    struct in_addr box; memcpy(&box.s_addr, box_ip, 4);
    char p[48]; snprintf(p, sizeof p, "/api/dclog?sec=%s", sec);
    size_t by = 0; uint32_t tk = 0; int c = 0;
    for (int tries = 1; tries <= 2 && c != 200; tries++) {
        progress("report: sending %u bytes to the box (try %d)...", (unsigned)n, tries);
        c = http(box, "box", "POST", p, full, n, &by, &tk, 20000);
        if (c != 200) { rep_log(&rep, "report: try %d gave %d after %lu ms", tries, c, (unsigned long)tk); thd_sleep(2000); }
    }
    report_sent = c == 200;
    show(report_sent ? C_OK : C_BAD, report_sent ? "report on the box's page (Dreamcast test reports)" : "report could not be sent to the box (HTTP %d)", c);
}

static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(REP_QR_MAXVER)], qtmp[qrcodegen_BUFFER_LEN_FOR_VERSION(REP_QR_MAXVER)];
static char qtext[4096];
static void show_qr(void) {
    vid_clear(255, 255, 255);
    if (!rep_qr(&rep, qr, qtmp, qtext, sizeof qtext)) { vid_clear(0, 0, 0); show(C_BAD, "the summary does not fit a QR code"); return; }
    int n = qrcodegen_getSize(qr), scale = 456 / (n + 8);
    if (scale > 6) scale = 6;
    if (scale < 1) scale = 1;
    int w = rep_qr_draw(qr, vram_s, 640, 12, (480 - (n + 8) * scale) / 2, scale);
    int x = 12 + w + 8, y = 40;
    char t[40];
    snprintf(t, sizeof t, "%d passed", rep.pass); bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x0000, 0xFFFF, 16, true, t); y += 26;
    snprintf(t, sizeof t, "%d failed", rep.fail); bfont_draw_str_ex(vram_s + y * 640 + x, 640, rep.fail ? C_BAD : 0x0000, 0xFFFF, 16, true, t); y += 26;
    snprintf(t, sizeof t, "%d skipped", rep.skip); bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x0000, 0xFFFF, 16, true, t); y += 40;
    bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x0000, 0xFFFF, 16, true, report_sent ? "page: yes" : "page: no"); y += 26;
    bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x0000, 0xFFFF, 16, true, sd_saved ? "SD: yes" : "SD: no"); y += 40;
    bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x7BEF, 0xFFFF, 16, true, "A: log"); y += 26;
    bfont_draw_str_ex(vram_s + y * 640 + x, 640, 0x7BEF, 0xFFFF, 16, true, "Start: menu");
}

/* ---------- switching: serial <-> SD <-> W5500 and serial speeds, as games and loaders do ----------
   Each step goes on the screen before it starts (a hang shows the step), and every change from one
   mode to the next is counted: works / fails and the slowest time. The cable decides the mode from
   what the Dreamcast does on the port (spi_slave.c) and follows its serial speed (baud_model.h). */
enum { SW_SER115, SW_SER57, SW_SER230, SW_SER1M5, SW_SD, SW_W55, SW_N };
static const char *sw_name[SW_N] = { "serial 115200", "serial 57600", "serial 230400", "serial 1562500", "SD", "W5500" };
static struct { int ok, bad; uint32_t worst; } sw_t[SW_N][SW_N];
static bool sw_serial(int baud, uint32_t *took) {
    char got[96];
    ser_open(baud);
    uint64_t t0 = ms();
    while (ms() - t0 < 8000) if (at("AT", "OK", 400, got, sizeof got) == 1) { *took = (uint32_t)(ms() - t0); return true; }
    *took = (uint32_t)(ms() - t0);
    return false;
}
static bool sw_sd(uint32_t *took) {
    static uint8_t b0[512] __attribute__((aligned(32)));
    uint64_t t0 = ms();
    bool ok = sd_init() == 0 && sd_read_blocks(0, 1, b0) == 0 && b0[510] == 0x55 && b0[511] == 0xAA;
    sd_shutdown();
    *took = (uint32_t)(ms() - t0);
    return ok;
}
static bool sw_w5500(uint32_t *took) {
    uint64_t t0 = ms();
    bool ok = w5500_adapter_init(NULL, true) >= 0;
    w5500_off();
    *took = (uint32_t)(ms() - t0);
    return ok;
}
static void switch_test(int rounds) {
    if (loaded_serial()) { result("switch", 'S', "started through dcload-serial: the serial port is taken"); return; }
    /* one round: every change at least once, serial speeds between SD uses */
    static const int round[] = { SW_SER115, SW_SD, SW_SER115, SW_W55, SW_SER115, SW_W55, SW_SD, SW_SER57, SW_SD,
                                 SW_SER230, SW_SD, SW_SER115, SW_W55, SW_SD, SW_SER57, SW_SER230, SW_SER1M5, SW_SD,
                                 SW_SER1M5, SW_W55, SW_SER1M5, SW_SER115 };
    const int nst = (int)(sizeof round / sizeof round[0]);
    if (rounds < 1) rounds = 5;
    memset(sw_t, 0, sizeof sw_t);
    show(C_DIM, "switching: %d rounds of %d steps (a hang shows the step)", rounds, nst);
    show(C_DIM, " ");
    int prev = -1, fails = 0;
    for (int r = 1; r <= rounds; r++) {
        for (int i = 0; i < nst; i++) {
            int m = round[i];
            progress("round %d step %d: %s%s%s...", r, i + 1, prev >= 0 ? sw_name[prev] : "", prev >= 0 ? " -> " : "", sw_name[m]);
            rep_log(&rep, "switch r%d s%d: %s -> %s", r, i + 1, prev >= 0 ? sw_name[prev] : "-", sw_name[m]);
            uint32_t took = 0; bool ok;
            switch (m) {
            case SW_SER115: ok = sw_serial(115200, &took); break;
            case SW_SER57:  ok = sw_serial(57600, &took); break;
            case SW_SER230: ok = sw_serial(230400, &took); break;
            case SW_SER1M5: ok = sw_serial(1562500, &took); break;
            case SW_SD:     ok = sw_sd(&took); break;
            default:        ok = sw_w5500(&took); break;
            }
            if (prev >= 0) {
                if (ok) sw_t[prev][m].ok++; else sw_t[prev][m].bad++;
                if (took > sw_t[prev][m].worst) sw_t[prev][m].worst = took;
            }
            if (!ok) {
                fails++;
                show(C_BAD, "round %d step %d: %s -> %s failed (%lu ms)", r, i + 1, prev >= 0 ? sw_name[prev] : "-", sw_name[m], (unsigned long)took);
                show(C_DIM, " ");
            }
            prev = m;
        }
    }
    progress("switching: done, %d failed steps", fails);
    for (int a = 0; a < SW_N; a++)
        for (int b = 0; b < SW_N; b++) {
            if (!sw_t[a][b].ok && !sw_t[a][b].bad) continue;
            char nm[48]; snprintf(nm, sizeof nm, "switch %s>%s", sw_name[a], sw_name[b]);
            result(nm, sw_t[a][b].bad ? 'F' : 'P', "%d of %d worked, slowest %lu ms", sw_t[a][b].ok,
                   sw_t[a][b].ok + sw_t[a][b].bad, (unsigned long)sw_t[a][b].worst);
        }
}

/* ---------- one test, from the menu or from the automatic run ----------
   kind: 'A' serial, 'B' W5500, 'X' modem, 'Y' BBA (sub unused), 'U' SD (sub: SDT_* | SDT_ISP),
   'D' switching (sub: rounds), 'L' speed (sub: SP_*). Everything it started goes down again at the end,
   so the next test starts as after a reset. interactive: the QR code and Start at the end. */
enum { SDT_ISP = 0x100 };
static bool box_report_w5500(const char *sec);
static void test_run(char kind, unsigned sub, bool interactive) {
    path_name = kind == 'A' ? "serial" : kind == 'B' ? "w5500" : kind == 'X' ? "modem" : kind == 'Y' ? "bba"
              : kind == 'U' ? "sd" : kind == 'L' ? "speed" : kind == 'N' ? "dcnet" : "switch";
    const char *sec = path_name;
    rep_init(&rep, DCC_BUILD, path_name);
    if (only[0]) rep_log(&rep, "only these checks (the test plan's step): %s", only);
    report_sent = sd_saved = false;
    show(C_TXT, "testing: %s", path_name);
    if (!plan_running) vm_status("TESTING", path_name);   /* the automatic run shows its own step */
    sp_left_up = 0;
    bool offline = kind == 'U' || kind == 'D';
    if (kind == 'N') {
        dcnet_test(sub);                          /* brings its ways up and down itself, and sends the report */
    } else if (kind == 'L') {
        speed_run(sub);
    } else if (kind == 'U') {                     /* no network: the report goes on the card (and the QR code) */
        unsigned what = sub & SDT_ALL;
        rep_log(&rep, "sd test:%s%s%s%s", what & SDT_READ ? " read" : "", what & SDT_FILE ? " files" : "", what & SDT_SHARED ? " shared" : "",
                sub & SDT_ISP ? " isp" : "");
        if (loaded_serial()) result("sd.init", 'S', "dcload-serial holds the serial port");
        else if (what) sd_checks(what);
        else sd_there = true;
        if (sub & SDT_ISP) {
            isp_checks();
            if (sd_there && !loaded_serial()) {
                static uint8_t b0[512] __attribute__((aligned(32)));
                mk("starting the card after the flash reads");
                if (sd_init() != 0) result("sd.after_isp", 'F', "the card did not start again after the flash reads");
                else if (sd_read_blocks(0, 1, b0) != 0) result("sd.after_isp", 'F', "block 0 could not be read after the flash reads");
                else result("sd.after_isp", 'P', "block 0 still reads after the flash reads");
                sd_shutdown();
            }
        }
    } else if (kind == 'D') {
        sd_there = true;                          /* the switching test uses the card itself */
        switch_test((int)sub);
    } else {
        bool up = kind == 'A' ? path_serial() : kind == 'B' ? path_w5500() : kind == 'X' ? path_modem() : path_bba();
        if (up) {
            net_checks();
            if (kind == 'B' && only[0] && want("miso.sweep")) miso_sweep();   /* only when named: it changes the cable */
            if (kind == 'A' && (want("fast") || want("udp.burst") || want("speed.down") || want("speed.up") || want("kos.drops"))) {
                /* then the Dreamcast's fastest rate: a second call at 1562500 with the line test and the
                   speed down and up; the report goes out on it (or on a new call at 115200) */
                ppp_hangup(true); net_shutdown();
                static const int fast[] = { 1562500 };
                bool isup = false;
                ser_speed_ladder(fast, 1, true, &isup);
                if (!isup) { stag[0] = 0; up = ser_call(115200); }
            }
            if (up) send_report(sec);
        }
        else result("net", 'S', "the network path did not come up: no network checks, no report on the page");
        if (kind == 'A' || kind == 'X') ppp_hangup(kind == 'A');
        /* the automatic run: a line that did not come up still sends its report, over the W5500 */
        if (!up && !interactive && (kind == 'A' || kind == 'X')) { net_shutdown(); box_report_w5500(sec); }
    }
    if (offline) {
        size_t n = rep_full(&rep, full, sizeof full); sd_save_report(full, n);
        if (sd_saved) show(C_OK, "report saved: /sd/DCCHECK.TXT");
        if (!interactive) box_report_w5500(sec);   /* the automatic run: to the box too, over the W5500 */
    }
    if (!plan_running) vm_done("DONE", rep.pass, rep.fail, rep.skip);
    if (interactive) {
        bool qr_view = true;
        show_qr();
        for (;;) {
            uint32_t k = wait_button(CONT_A | CONT_START);
            if (k & CONT_START) break;
            qr_view = !qr_view;
            if (qr_view) show_qr(); else { vid_clear(0, 0, 0); redraw(); }
        }
    }
    if (sp_left_up & (SP_SER | SP_MDM)) ppp_hangup(sp_left_up & SP_SER);
    net_shutdown();
    if (kind == 'B' || (sp_left_up & SP_W55)) w5500_off();
    if (kind == 'Y' || (sp_left_up & SP_BBA)) bba_shutdown();
    memset(box_ip, 0, sizeof box_ip);
}

/* ---------- the automatic test run ----------
   The plan comes from the box at start (/api/testplan: tools/dccheck/testplan.txt of the newest test
   build, or the page's own). Armed on the page ("Automatic test run"), dccheck runs it on its own after
   a 10 s countdown (any button stops it) and takes a newer dccheck without asking first; Right in the
   menu runs it any time. Each step sends its report as usual; the run ends with a summary (sec "auto")
   that lists every step and its failed results, and the box says the session is ready. */
static char plan[4096]; static bool plan_have;
/* the W5500 up just for a word with the box (start, progress, a report of an offline step) */
static bool w55_up_quiet(struct in_addr *box) {
    if (loaded_serial() || w5500_adapter_init(NULL, true) < 0) return false;
    netif_t *n;
    if (net_fresh() != 0 || !(n = net_default_dev) || !n->ip_addr[0]) { net_shutdown(); w5500_off(); return false; }
    eth_box(n, box_ip);
    memcpy(&box->s_addr, box_ip, 4);
    return true;
}
static void w55_down_quiet(void) { net_shutdown(); w5500_off(); memset(box_ip, 0, sizeof box_ip); }
static void box_post(const char *path) {
    struct in_addr box;
    if (!w55_up_quiet(&box)) return;
    size_t by = 0; uint32_t tk = 0;
    http(box, "box", "POST", path, "", 0, &by, &tk, 8000);
    w55_down_quiet();
}
static bool box_report_w5500(const char *sec) {
    struct in_addr box;
    progress("report: to the box over the W5500...");
    if (!w55_up_quiet(&box)) { show(C_WARN, "report: no W5500 to send it on (it is on the card / QR code)"); return false; }
    send_report(sec);
    w55_down_quiet();
    return report_sent;
}
/* ---------- DCNet (the plan's "dcnet w5500|bba|serial") ----------
   The box takes the next programs to DCNet for 90 s (its setting stays), this one asks for an address or
   calls as a game does, looks at what DCNet gave, and puts the box back. Breaks something off on the way,
   the 90 s end by themselves. */
enum { DN_W55 = 0, DN_BBA, DN_SER };
static int dcnet_try(const char *body) {                 /* to box_ip; the HTTP status */
    struct in_addr b; memcpy(&b.s_addr, box_ip, 4);
    size_t by = 0; uint32_t tk = 0;
    return http(b, "box", "POST", "/api/net", body, strlen(body), &by, &tk, 8000);
}
static bool dcnet_look(uint64_t t0) {                    /* what DCNet gave; false = nothing of DCNet's */
    netif_t *n = net_default_dev;
    if (!n || !n->ip_addr[0]) { result("dcnet.addr", 'F', "no address after %lu ms (the box's log says how far it came)", (unsigned long)(ms() - t0)); return false; }
    static const uint8_t own[3] = { 192, 168, 98 };
    bool here = !memcmp(n->ip_addr, own, 3);
    result("dcnet.addr", here ? 'F' : 'P', "%d.%d.%d.%d gw %d.%d.%d.%d dns %d.%d.%d.%d after %lu ms%s", n->ip_addr[0], n->ip_addr[1], n->ip_addr[2], n->ip_addr[3],
           n->gateway[0], n->gateway[1], n->gateway[2], n->gateway[3], n->dns[0], n->dns[1], n->dns[2], n->dns[3], (unsigned long)(ms() - t0),
           here ? ": the box's own network, not DCNet's (a box older than this test?)" : "");
    if (here) return false;
    int got = 0; uint64_t sum = 0; uint8_t gw[4]; memcpy(gw, n->gateway[0] ? n->gateway : n->dns, 4);
    for (int i = 0; i < 5; i++) if (ping_once(gw, 1500)) { got++; sum += ping_us; }
    if (got) result("dcnet.ping", 'P', "DCNet's gateway: %d of 5 answered, %lu ms", got, (unsigned long)(sum / (unsigned)got / 1000));
    else result("dcnet.ping", 'I', "DCNet's gateway does not answer pings");
    struct in_addr a; uint32_t t = 0; bool r = resolve("dreamcast.online", &a, &t);
    result("dcnet.dns", r ? 'P' : 'I', "dreamcast.online: %s in %lu ms", r ? inet_ntoa(a) : "no address from DCNet's DNS", (unsigned long)t);
    return true;
}
static void dcnet_test(unsigned way) {
    struct in_addr box;
    show(C_DIM, "dcnet: asking the box for DCNet (90 s)...");
    if (!w55_up_quiet(&box)) { result("dcnet.set", 'S', "no W5500 to ask the box on"); return; }
    int c = dcnet_try("dcnettry=90");
    uint64_t t0 = ms();
    w55_down_quiet();
    if (c != 200) { result("dcnet.set", 'F', "the box answered %d", c); return; }
    bool sent = false;
    if (way == DN_SER) {
        ser_user = "dreamcast"; ser_pass = "password";       /* DCNet's login: any name, this password */
        if (ser_call(115200)) { dcnet_look(t0); ppp_hangup(true); }
        ser_user = "dream"; ser_pass = "cast";
        net_shutdown();
        if (w55_up_quiet(&box)) dcnet_try("dcnettry=0");
        w55_down_quiet();
    } else {
        bool dev = way == DN_BBA ? bba_init() >= 0 : w5500_adapter_init(NULL, true) >= 0;
        if (!dev) result("dcnet.addr", way == DN_BBA ? 'S' : 'F', way == DN_BBA ? "no broadband adapter" : "no W5500 answered on the serial port");
        else {
            net_fresh();
            if (dcnet_look(t0)) {
                static const uint8_t own[4] = { 192, 168, 98, 1 };
                bool r = false; for (int i = 0; i < 3 && !r; i++) r = ping_once(own, 1500);
                result("dcnet.box", r ? 'P' : 'F', r ? "the box answers at 192.168.98.1 in %lu ms" : "the box does not answer at 192.168.98.1 (openMenu could not switch back)", (unsigned long)(ping_us / 1000));
                set_box_ip();
                if (r && dcnet_try("dcnettry=0") == 200) { send_report("dcnet"); sent = report_sent; }
            }
            net_shutdown();
            if (way == DN_BBA) bba_shutdown(); else w5500_off();
            memset(box_ip, 0, sizeof box_ip);
        }
    }
    if (sent) return;
    while (way != DN_SER && ms() - t0 < 91000) thd_sleep(200);   /* the box is on its own network again by itself */
    box_report_w5500("dcnet");
}
static void plan_fetch(struct in_addr box) {
    size_t len = 0;
    int c = http_get_buf(box, "/api/testplan", (uint8_t *)plan, sizeof plan - 1, &len, 30000, false);
    plan[c == 200 ? len : 0] = 0;
    plan_have = c == 200 && !strncmp(plan, "source ", 7);
    plan_armed = c == 200 && strstr(plan, "\nauto 1\n");   /* armed counts even when the plan itself did not come (it is asked for again) */
}
typedef struct { char kind; unsigned sub; int rate; char name[24]; char only[96]; } step_t;
static int plan_parse(step_t *st, int cap) {
    int n = 0;
    for (char *l = plan; l && *l && n < cap; ) {
        char *e = strchr(l, '\n'); if (e) *e = 0;
        char *h = strchr(l, '#'); if (h) *h = 0;
        char line[200]; snprintf(line, sizeof line, "%s", l);
        if (h) *h = '#';
        char *w[12]; int k = 0;
        for (char *t = strtok(line, " \t\r"); t && k < 12; t = strtok(NULL, " \t\r")) w[k++] = t;
        step_t s; memset(&s, 0, sizeof s);
        int first_check = 1;                       /* words after the way (and its argument) name checks */
        if (k >= 1) {
            const char *a = k >= 2 ? w[1] : "";
            if (!strcmp(w[0], "serial")) s.kind = 'A';
            else if (!strcmp(w[0], "w5500")) s.kind = 'B';
            else if (!strcmp(w[0], "modem")) s.kind = 'X';
            else if (!strcmp(w[0], "bba")) s.kind = 'Y';
            else if (!strcmp(w[0], "switch")) { s.kind = 'D'; s.sub = k >= 2 ? (unsigned)atoi(a) : 2; first_check = 2; }
            else if (!strcmp(w[0], "wait")) { s.kind = 'W'; s.sub = k >= 2 ? (unsigned)atoi(a) : 10; first_check = 2; }
            else if (!strcmp(w[0], "dcnet")) { s.kind = 'N'; s.sub = !strcmp(a, "bba") ? DN_BBA : !strcmp(a, "serial") ? DN_SER : DN_W55; first_check = 2; }
            else if (!strcmp(w[0], "sd")) { s.kind = 'U'; s.sub = !strcmp(a, "files") ? SDT_FILE : !strcmp(a, "isp") ? SDT_ISP : SDT_READ; first_check = 2; }
            else if (!strcmp(w[0], "speed")) {
                s.kind = 'L'; first_check = 2;
                s.sub = !strcmp(a, "w5500") ? SP_W55 : !strcmp(a, "modem") ? SP_MDM : !strcmp(a, "bba") ? SP_BBA
                      : !strcmp(a, "all") ? SP_SER | SP_W55 | SP_MDM | SP_BBA : SP_SER;
            }
            if (s.kind) {
                int o = snprintf(s.name, sizeof s.name, "%s", w[0]);
                if (first_check == 2 && k >= 2) snprintf(s.name + o, sizeof s.name - (size_t)o, " %s", a);
                for (int i = first_check; i < k; i++) {
                    if (s.kind == 'L' && w[i][0] >= '1' && w[i][0] <= '9') { s.rate = atoi(w[i]); continue; }   /* speed serial 1562500 */
                    size_t ol = strlen(s.only);
                    snprintf(s.only + ol, sizeof s.only - ol, "%s%s", ol ? " " : "", w[i]);
                }
                st[n++] = s;
            }
        }
        if (e) *e = '\n';
        l = e ? e + 1 : NULL;
    }
    return n;
}
static void plan_run(void) {
    static step_t st[40]; static char copy[sizeof plan];
    memcpy(copy, plan, sizeof copy);
    int n = plan_parse(st, 40);
    memcpy(plan, copy, sizeof plan);
    if (!n) { show(C_BAD, "the test plan has no steps"); return; }
    static struct { int pass, fail, skip; char failed[64]; } res[40];
    memset(res, 0, sizeof res);
    char q[48]; snprintf(q, sizeof q, "/api/testplan?started=%d", n);
    box_post(q);
    uint64_t t0 = ms();
    for (int i = 0; i < n; i++) {
        memset(con, 0, sizeof con); memset(conc, 0, sizeof conc); vid_clear(0, 0, 0);
        show(C_TXT, "automatic test run: step %d of %d: %s", i + 1, n, st[i].name);
        { char md[13]; snprintf(md, sizeof md, "AUTO %d/%d", i + 1, n); vm_status(md, st[i].name); }
        char pq[96], nm[24]; snprintf(nm, sizeof nm, "%s", st[i].name);
        for (char *c = nm; *c; c++) if (*c == ' ') *c = '+';
        snprintf(pq, sizeof pq, "/api/testplan?step=%d&of=%d&name=%s", i + 1, n, nm);
        box_post(pq);
        if (st[i].kind == 'W') { thd_sleep(st[i].sub * 1000u); continue; }
        snprintf(only, sizeof only, "%s", st[i].only);   /* only these checks (empty: all) */
        if (only[0]) show(C_DIM, "only: %s", only);
        plan_running = true;
        sp_rate = st[i].rate;
        test_run(st[i].kind, st[i].sub, false);
        sp_rate = 0;
        plan_running = false;
        only[0] = 0;
        res[i].pass = rep.pass; res[i].fail = rep.fail; res[i].skip = rep.skip;
        int fl = 0;
        for (int k = 0; k < rep.n; k++) if (rep.r[k].st == 'F' && fl < (int)sizeof res[i].failed - 22)
            fl += snprintf(res[i].failed + fl, sizeof res[i].failed - (size_t)fl, "%s%s", fl ? " " : "", rep.r[k].name);
        thd_sleep(1000);
    }
    /* the summary: one line a step, the failed results named, so the next plan can be just those */
    rep_init(&rep, DCC_BUILD, "auto");
    rep_log(&rep, "automatic test run: %d steps in %lu s", n, (unsigned long)((ms() - t0) / 1000));
    for (int i = 0; i < n; i++) {
        char nm[20]; snprintf(nm, sizeof nm, "%d %s", i + 1, st[i].name);
        if (st[i].kind == 'W') { rep_add(&rep, nm, 'I', "waited %u s", st[i].sub); continue; }
        rep_add(&rep, nm, res[i].fail ? 'F' : res[i].pass ? 'P' : 'S', "pass=%d fail=%d skip=%d%s%s%s%s", res[i].pass, res[i].fail, res[i].skip,
                res[i].failed[0] ? "; failed: " : "", res[i].failed, st[i].only[0] ? "; only " : "", st[i].only);
    }
    memset(con, 0, sizeof con); memset(conc, 0, sizeof conc); vid_clear(0, 0, 0);
    show(C_TXT, "automatic test run: done, %d steps", n);
    {   /* the VMU: every result of every step together */
        int tp = 0, tf = 0, ts = 0;
        for (int i = 0; i < n; i++) { tp += res[i].pass; tf += res[i].fail; ts += res[i].skip; }
        vm_done("AUTO DONE", tp, tf, ts);
    }
    box_report_w5500("auto");
    show(report_sent ? C_OK : C_BAD, report_sent ? "the results are on the box: download the session log on the page"
                                                 : "the summary did not reach the box: it is on the screen (QR code)");
    show_qr();
    wait_button(CONT_START);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    dbgio_dev_select("null");            /* KOS's own messages must not go out of the serial port (PPP) */
    vid_set_mode(DM_640x480, PM_RGB565);
    vid_clear(0, 0, 0);
    t_start = ms();
    {   /* 0.5.1.37-50aab3b shown as 0.5.1.37 (50aab3b) */
        const char *b = DCC_BUILD, *d = strchr(b, '-');
        if (d) snprintf(title, sizeof title, "dccheck %.*s (%s) - DC-PicoLink test", (int)(d - b), b, d + 1);
        else snprintf(title, sizeof title, "dccheck %s - DC-PicoLink test", b);
    }
    self_update();                        /* also fetches the test plan (plan_fetch) */
    /* self_update can stop before asking (no W5500 at first, no address yet): ask again, and an armed run
       whose plan did not come (GitHub slow) asks twice more. The run was missed on 2026-12-17. */
    for (int tries = 0; tries < 3 && !plan_have && !loaded_serial(); tries++) {
        if (tries && !plan_armed) break;          /* not armed: one more look is enough */
        struct in_addr box;
        if (tries) { progress("the automatic test run is armed: asking the box for its plan again..."); thd_sleep(3000); }
        if (w55_up_quiet(&box)) { plan_fetch(box); w55_down_quiet(); }
    }
    if (plan_armed && !plan_have) { show(C_BAD, "the automatic test run is armed but the box sent no plan (GitHub?): Right in the menu tries again"); thd_sleep(4000); plan_armed = false; }
    thd_sleep(1500);
    if (plan_armed) {                     /* armed on the page: hands free after a countdown */
        bool go = true;
        for (int s = 10; s > 0 && go; s--) {
            progress("automatic test run starts in %d s (any button: the menu instead)", s);
            { char c[13]; snprintf(c, sizeof c, "in %d s", s); vm_status("AUTO RUN", c); vm_line("any button: the menu"); vm_draw(); }
            for (int k = 0; k < 10 && go; k++) { thd_sleep(100); if (buttons() & (CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START)) go = false; }
        }
        if (go) plan_run();
    }
    for (int run = 1; ; run++) {
    memset(con, 0, sizeof con); memset(conc, 0, sizeof conc);
    vid_clear(0, 0, 0);
    report_sent = sd_saved = false;
    rep_init(&rep, DCC_BUILD, "menu");
    {   static const char *const mi[] = { "A Serial", "B W5500", "^ SD card", "v Switching", "X Modem", "Y BBA",
                                          "< Speed", "> Auto run", "St DC menu" };
        vm_menu("DCCHECK", mi, (int)(sizeof mi / sizeof mi[0])); }
    show(C_TXT, "Pick a test (each runs on its own):");
    show(C_TXT, " A  serial cable: AT, rates, PPP call");
    show(C_TXT, " B  W5500 over the cable");
    show(C_TXT, " Up    SD card in the cable's slot (+ ISP settings)");
    show(C_TXT, " Down  switching: serial, SD, W5500 and speeds");
    show(C_TXT, " X  Dreamcast modem -> USB modem on the box");
    show(C_TXT, " Y  broadband adapter -> the box's wired port");
    show(C_TXT, " Left  speed: serial at every rate, W5500, modem, BBA");
    show(C_TXT, " Right automatic test run: the box's test plan, no buttons");
    show(C_DIM, " Start  back to the Dreamcast menu.");
    show(C_DIM, " After a test, Start comes back here for the next one.");
    if (run > 1) show(C_DIM, " (run %d: if a test misbehaves now, reset the Dreamcast and try it first)", run);
    if (loaded_serial()) show(C_WARN, "loaded through dcload-serial: serial, W5500 and SD need a disc/SD start");
    uint32_t b = wait_button(CONT_A | CONT_B | CONT_X | CONT_Y | CONT_DPAD_UP | CONT_DPAD_DOWN | CONT_DPAD_LEFT | CONT_DPAD_RIGHT | CONT_START);
    if (b & CONT_START) arch_menu();                  /* the Dreamcast's own menu (returning from main left some loaders on a black screen) */
    if (b & CONT_DPAD_RIGHT) {
        struct in_addr box;
        progress("asking the box for the test plan...");
        if (w55_up_quiet(&box)) { plan_fetch(box); w55_down_quiet(); }
        if (!plan_have) { show(C_BAD, "no test plan from the box (W5500, box 0.5.0.11 or newer, Internet for GitHub's plan)"); thd_sleep(4000); continue; }
        plan_run();
        continue;
    }
    if (b & CONT_DPAD_UP) {
        {   static const char *const si[] = { "A Read", "B Files", "X Shared", "Y ISP flash", "St All" };
            vm_menu("SD CARD", si, 5); }
        show(C_TXT, "SD card: which test?");
        show(C_TXT, " A  read: start the card, block 0, 1 MB read speed");
        show(C_TXT, " B  files: FAT, write 256 KB, read it back, delete");
        show(C_TXT, " X  shared: 60 s of reads while you use the page");
        show(C_TXT, " Y  ISP settings in the flash, then block 0 again");
        show(C_TXT, " Start  all of them in a row");
        uint32_t s2 = wait_button(CONT_A | CONT_B | CONT_X | CONT_Y | CONT_START);
        unsigned what = s2 & CONT_A ? SDT_READ : s2 & CONT_B ? SDT_FILE : s2 & CONT_X ? SDT_SHARED : s2 & CONT_Y ? SDT_ISP : SDT_ALL | SDT_ISP;
        test_run('U', what, true);
    } else if (b & CONT_DPAD_DOWN) test_run('D', 5, true);
    else if (b & CONT_DPAD_LEFT) test_run('L', speed_ask(), true);
    else test_run(b & CONT_A ? 'A' : b & CONT_B ? 'B' : b & CONT_X ? 'X' : 'Y', 0, true);
    }
    return 0;
}
