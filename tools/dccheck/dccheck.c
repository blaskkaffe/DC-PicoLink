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
#include <kos/net.h>
#include <ppp/ppp.h>
#include <fat/fs_fat.h>
#include <sys/socket.h>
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
static bool sd_there, sd_saved;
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
    if (sd_blockdev_for_partition(0, &dev, &pt) != 0) { result("sd.fat", 'F', "no first partition"); return; }
    mk("mounting FAT");
    fs_fat_init();
    if (fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE) != 0) { result("sd.fat", 'F', "partition type %02X: not FAT", pt); return; }
    int files = 0; file_t d = fs_open("/sd", O_RDONLY | O_DIR);
    if (d >= 0) { while (fs_readdir(d)) files++; fs_close(d); }
    result("sd.fat", 'P', "partition type %02X, %d entries in the root", pt, files);

    /* write, read back, delete: 256 KB with a pattern */
    if (what & SDT_FILE) {
    static uint8_t wb[16384], rb[16384];
    mk("writing DCCHECK.BIN");
    uint64_t tw = ms(); bool ok = true;
    FILE *f = fopen("/sd/DCCHECK.BIN", "wb");
    if (!f) ok = false;
    for (int k = 0; ok && k < 16; k++) {
        for (int i = 0; i < (int)sizeof wb; i++) wb[i] = (uint8_t)(i * 7 + k * 13 + (i >> 8));
        if (fwrite(wb, 1, sizeof wb, f) != sizeof wb) ok = false;
    }
    if (f && fclose(f) != 0) ok = false;
    uint64_t dtw = ms() - tw;
    result("sd.write", ok ? 'P' : 'F', "256 KB in %lu ms = %lu KB/s", (unsigned long)dtw, (unsigned long)(dtw ? 262144 / dtw : 0));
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
                thd_sleep(1000);
                if (fs_fat_mount("/sd", &dev, FS_FAT_MOUNT_READWRITE) != 0) { result("sd.readback2", 'F', "the card's file system could not be read again"); break; }
            }
            mk(pass ? "reading it back again" : "reading it back");
            uint64_t tr = ms(); int bad = 0, err = 0; long first = -1; int got = -1, want = -1; uint64_t tfail = 0;
            f = fopen("/sd/DCCHECK.BIN", "rb");
            if (!f) err = errno;
            for (int k = 0; f && k < 16; k++) {
                uint64_t t1 = ms();
                errno = 0;
                if (fread(rb, 1, sizeof rb, f) != sizeof rb) { err = errno ? errno : -1; tfail = ms() - t1; bad += 32 * (16 - k); first = (long)k * 16384; got = -2; break; }
                for (int i = 0; i < (int)sizeof wb; i++) wb[i] = (uint8_t)(i * 7 + k * 13 + (i >> 8));
                for (int s = 0; s < 32; s++) {               /* 512-byte sectors */
                    if (!memcmp(rb + s * 512, wb + s * 512, 512)) continue;
                    bad++;
                    if (first < 0) for (int i = s * 512; i < s * 512 + 512; i++) if (rb[i] != wb[i]) { first = (long)k * 16384 + i; got = rb[i]; want = wb[i]; break; }
                }
            }
            if (f) fclose(f); else bad = 512;
            uint64_t dtr = ms() - tr;
            const char *nm = pass ? "sd.readback2" : "sd.readback";
            if (!f) result(nm, 'F', "the file could not be opened (errno %d)", err);
            else if (got == -2) result(nm, 'F', "read error at byte %ld (errno %d, that read took %lu ms), %d of 512 sectors not read",
                                       first, err, (unsigned long)tfail, bad);
            else if (bad) result(nm, 'F', "%d of 512 sectors differ, first at byte %ld (%02X, wanted %02X)", bad, first, got & 255, want & 255);
            else result(nm, pass ? 'I' : 'P', pass ? "same data now: the first read failed or was stale" : "same data, %lu ms = %lu KB/s",
                        (unsigned long)dtr, (unsigned long)(dtr ? 262144 / dtr : 0));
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
            if (!bad1) break;
        }
    }
    mk("deleting it");
    result("sd.delete", unlink("/sd/DCCHECK.BIN") == 0 ? 'P' : 'F', "test file removed");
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
    if (!sd_there) return;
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
static int sp_rate;                                /* the plan's "speed serial <rate>": that rate only, with KallistiOS's receiver as it is,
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
/* ppp_modem_init with a chosen speed: KallistiOS's own always asks V.8 (up to 33600) */
static int mdm_dial(const char *num, modem_speed_t sp, int *rate) {
    if (!modem_init()) return -1;
    modem_set_mode(MODEM_MODE_REMOTE, sp);
    if (modem_wait_dialtone(5000)) { modem_shutdown(); return -2; }
    if (!modem_dial(num)) { modem_shutdown(); return -3; }
    uint64_t t = ms();
    while (ms() - t < 60000 && modem_is_connecting()) thd_pass();
    if (!modem_is_connected()) { modem_shutdown(); return -4; }
    *rate = (int)modem_get_connection_rate();
    return 0;
}
/* one call: dial, PPP over it (a watchdog ends a ppp_connect that never finishes), byte counts.
   Session 7: at 33600 the Dreamcast's modem took 451 bytes and the box's got 14; the second call at
   14400 (V.32bis) shows whether KallistiOS's modem carries data at all at a slower rate. */
static bool mdm_call(const char *tag, modem_speed_t sp) {
    char nm[20];
    ppp_init();
    int rate = 0; uint64_t t0 = ms();
    int e = mdm_dial("1111111", sp, &rate);             /* 7 digits, as games: the box logs what it heard */
    snprintf(nm, sizeof nm, "modem.dial%s", tag);
    if (e == 0) result(nm, 'P', "connected at %d bps after %lu ms", rate, (unsigned long)(ms() - t0));
    else result(nm, 'F', "no connection (%s) after %lu ms", e == -2 ? "no dial tone" : e == -3 ? "dial failed" : e == -4 ? "no carrier in 60 s" : "modem init",
                (unsigned long)(ms() - t0));
    if (e != 0) { ppp_shutdown(); return false; }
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
    if (mdm_call("", MODEM_SPEED_V8_AUTO)) return true;
    show(C_DIM, "modem: again at 14400 (V.32bis)...");
    thd_sleep(8000);                               /* the box hangs up and gives a dial tone again */
    ser_bps = 14400;
    return mdm_call("@14k", MODEM_SPEED_V32BIS_14400);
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
    struct in_addr box; memcpy(&box.s_addr, n->gateway, 4);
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
              : kind == 'U' ? "sd" : kind == 'L' ? "speed" : "switch";
    const char *sec = path_name;
    rep_init(&rep, DCC_BUILD, path_name);
    if (only[0]) rep_log(&rep, "only these checks (the test plan's step): %s", only);
    report_sent = sd_saved = false;
    show(C_TXT, "testing: %s", path_name);
    if (!plan_running) vm_status("TESTING", path_name);   /* the automatic run shows its own step */
    sp_left_up = 0;
    bool offline = kind == 'U' || kind == 'D';
    if (kind == 'L') {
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
    memcpy(&box->s_addr, n->gateway, 4);
    memcpy(box_ip, n->gateway, 4);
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
