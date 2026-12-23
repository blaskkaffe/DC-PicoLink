/*
 * DC-PicoLink ESP32 side, step E-2: link to the cable, Wi-Fi, and a web page that shows
 * the cable's status lines and the serial traffic. PPP / DCNow! (E-3) and the W5500
 * network (E-4) come next and plug into link.c's deliver().
 */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_memory_utils.h"
#include "esp_cpu.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "app.h"
#include "sesslog_model.h"

/* the last status lines, kept through a restart that is not a power cut (RTC memory, not cleared at
   start): after a crash or a watchdog the log says why the ESP32 restarted and what it was doing */
#define CRUMB_N 8
#define CRUMB_MAGIC 0xDC1C0DE6u
typedef struct { uint32_t magic, next; char ver[32]; char line[CRUMB_N][112]; } crumbs_t;   /* ver: the firmware that wrote them */
static RTC_NOINIT_ATTR crumbs_t crumbs;
static crumbs_t before;                           /* what was there at start */

/* the crash report (ESP-IDF's panic text: reason, registers, backtrace), kept in RTC memory too: the
   panic handler's print functions are wrapped (CMakeLists.txt, -Wl,--wrap), so the next start can
   put it on the page. IRAM and RTC memory only here: the flash cache may be off in a panic. */
#define PANIC_MAGIC 0xDC1CDEADu
static RTC_NOINIT_ATTR struct { uint32_t magic, n; char t[900]; } panic_txt;
static void IRAM_ATTR pt_put(char c) {
    if (panic_txt.magic != PANIC_MAGIC) { panic_txt.magic = PANIC_MAGIC; panic_txt.n = 0; }
    if (panic_txt.n < sizeof panic_txt.t) panic_txt.t[panic_txt.n++] = c;
}
void __real_panic_print_str(const char *s);
void __real_panic_print_hex(int h);
void __real_panic_print_dec(int d);
void IRAM_ATTR __wrap_panic_print_str(const char *s) { for (const char *p = s; *p; p++) pt_put(*p); __real_panic_print_str(s); }
void IRAM_ATTR __wrap_panic_print_hex(int h) { for (int i = 0; i < 8; i++) { int c = (h >> (28 - 4 * i)) & 15; pt_put((char)(c < 10 ? '0' + c : 'a' + c - 10)); } __real_panic_print_hex(h); }
/* the reason ESP-IDF prints from panic.c itself (not wrapped there): an abort's message, a stack overflow's task */
void __real_esp_system_abort(const char *details) __attribute__((noreturn));
void IRAM_ATTR __attribute__((noreturn)) __wrap_esp_system_abort(const char *details) {
    static const char a[] = "abort: ";
    for (const char *p = a; *p; p++) pt_put(*p);
    for (const char *p = details ? details : "?"; *p; p++) pt_put(*p);
    pt_put('\n');
    __real_esp_system_abort(details);
}
void IRAM_ATTR __wrap_panic_print_dec(int d) { pt_put(d / 10 ? (char)('0' + d / 10 % 10) : ' '); pt_put((char)('0' + d % 10)); __real_panic_print_dec(d); }

/* ---- JSON helper ---- */
size_t json_escape(char *out, size_t cap, const char *s, size_t n) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 7 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c < 0x20 || c > 0x7E) o += (size_t)snprintf(out + o, cap - o, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    if (o < cap) out[o] = 0;
    return o;
}

/* ---- status lines: the last 120, their text packed in 6 KB (lines are ~90 characters, so
   usually all 120 fit; long ones push the oldest out sooner) ---- */
#define LOG_N   120
#define LOG_LEN 200
#define LOG_TXT 6144u
typedef struct { uint32_t num, t_ms, pos; uint8_t len; char src[7]; } log_ent_t;
static log_ent_t *logi;                          /* LOG_N entries } both in PSRAM when there is some (ext_alloc) */
static char *logt;                               /* LOG_TXT bytes  } */
static uint32_t log_tw;                          /* text bytes written so far */
static uint32_t log_next = 1;
static SemaphoreHandle_t log_lock;
static SemaphoreHandle_t tls_mx;

void tls_lock(void) { xSemaphoreTake(tls_mx, portMAX_DELAY); }
void tls_unlock(void) { xSemaphoreGive(tls_mx); }

/* a status line (shared by all parts: one copy of the formatting code; lines are rare, so the
   call costs nothing that matters) */
void say_line(const char *fmt, ...) {
    char t[180];
    va_list ap; va_start(ap, fmt);
    int k = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    log_add("esp32", t, (size_t)(k < (int)sizeof t ? k : (int)sizeof t - 1));
}

/* one HTTPS request, one at a time (tls_lock: RAM). The body goes to ev as it arrives, so
   nothing is copied twice. post: a form to send (POST), NULL = GET. Returns the HTTP status,
   0 if it failed (*er says why). */
int https_req(const char *url, http_event_handle_cb ev, int timeout_ms, const char *ua, const char *post, esp_err_t *er) {
    esp_http_client_config_t c = { .url = url, .event_handler = ev, .timeout_ms = timeout_ms,
                                   .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 1024,
                                   .buffer_size_tx = 2048,     /* GitHub's download redirects carry long URLs */
                                   .method = post ? HTTP_METHOD_POST : HTTP_METHOD_GET };
    if (!tcp_ok_here("https")) { if (er) *er = ESP_ERR_INVALID_STATE; return -1; }
    tls_lock();
    esp_http_client_handle_t h = esp_http_client_init(&c);
    esp_err_t e = ESP_ERR_NO_MEM;
    int code = 0;
    if (h) {
        if (ua) esp_http_client_set_header(h, "User-Agent", ua);
        if (post) {
            esp_http_client_set_header(h, "Content-Type", "application/x-www-form-urlencoded");
            esp_http_client_set_post_field(h, post, (int)strlen(post));
        }
        e = esp_http_client_perform(h);
        if (e == ESP_OK) code = esp_http_client_get_status_code(h);
        esp_http_client_cleanup(h);
    }
    tls_unlock();
    if (er) *er = e;
    return code;
}

/* zeroed memory for buffers that need no speed: PSRAM only. Falling back to internal RAM when
   PSRAM was short put big buffers into the internal RAM the stacks and Wi-Fi need (0.5.0.2: PSRAM
   down to 12 KB and internal RAM to 8 KB in the same session); NULL is the honest answer. */
void *ext_alloc(size_t n) {
    return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

/* a task with its stack in PSRAM, for tasks that never touch the flash: no NVS, no OTA, no
   partition writes, nothing that calls them (ESP-IDF asserts: the flash switches the cache, and so
   PSRAM, off while it works). Internal RAM if PSRAM has no room. task_ext_end: such a task ends. */
bool task_ext(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *h) {
    if (xTaskCreateWithCaps(fn, name, stack, arg, prio, h, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return true;
    return xTaskCreate(fn, name, stack, arg, prio, h) == pdPASS;
}
/* lwIP asserts (tcp_isn) when a TCP connection is opened from a task whose stack is in PSRAM,
   and the box restarts (0.5.0.6 at start: the port forwarding task). Every TCP connect asks here
   first: a mistake becomes a status line instead of a crash. */
bool tcp_ok_here(const char *who) {
    if (!esp_ptr_external_ram(esp_cpu_get_sp())) return true;
    say_line("bug: %s opens a TCP connection from a task with its stack in PSRAM; skipped (send this line)", who);
    return false;
}
void task_ext_end(void) {
    if (esp_ptr_external_ram(pxTaskGetStackStart(NULL))) vTaskDeleteWithCaps(NULL);
    else vTaskDelete(NULL);
}

/* ---- the testing session: every status line, every Dreamcast test report and (with "Record
   the serial bytes" on) the serial bytes as text, in one ring of 384 KB of PSRAM, so a whole
   session goes to the developer as one file: GET /api/session.txt (session.c). Owner's request,
   2026-12-12. The oldest text goes first when it is full. ---- */
#define SESS_SIZE (384u * 1024u)
static char *sess;
static uint32_t sess_wr;                          /* bytes written so far (position = sess_wr % SESS_SIZE) */
static SemaphoreHandle_t sess_lock;
void session_put(const char *t, size_t n) {
    if (!sess || !n) return;
    xSemaphoreTake(sess_lock, portMAX_DELAY);
    for (size_t i = 0; i < n; i++) sess[(sess_wr + i) % SESS_SIZE] = t[i];
    sess_wr += (uint32_t)n;
    xSemaphoreGive(sess_lock);
}
/* the ring's bytes from off (0 = the oldest kept) into out; returns how many; *left = still after them */
size_t session_read(uint32_t off, char *out, size_t cap, uint32_t *left) {
    *left = 0;
    if (!sess) return 0;
    xSemaphoreTake(sess_lock, portMAX_DELAY);
    uint32_t first = sess_wr > SESS_SIZE ? sess_wr - SESS_SIZE : 0, have = sess_wr - first;
    size_t n = 0;
    if (off < have) {
        n = have - off < cap ? have - off : cap;
        for (size_t i = 0; i < n; i++) out[i] = sess[(first + off + i) % SESS_SIZE];
        *left = have - off - (uint32_t)n;
    }
    xSemaphoreGive(sess_lock);
    return n;
}
/* ---- the session kept in flash too (sesslog_model.h): the box is powered by the Dreamcast, so
   every Dreamcast restart was a box restart and the session so far was gone (owner, 2026-12-12).
   The 128 KB the VPN profile uploads used (partition subtype 0x40, "vpnprof": uploads were taken
   out on 2026-12-11) hold the newest ~120 KB; at start they go back into the ring. The ring is
   copied to flash once a second. During a Dreamcast session (dc_session_busy) at most 1 KB a
   second and one 4 KB erase every 30 s (a flash write stops the caches for a moment: the box's
   rule is no big flash work during a call); between sessions the next sector is erased ahead. */
static const esp_partition_t *sl_part;
static sl_t sl;
static uint32_t sess_flushed;                     /* stream position copied to flash */
static bool sess_clear_flash;                     /* "New session": erase the flash when allowed */
static int sl_rd(void *c, uint32_t a, void *p, uint32_t n) { (void)c; return esp_partition_read(sl_part, a, p, n) != ESP_OK; }
static int sl_wr(void *c, uint32_t a, const void *p, uint32_t n) { (void)c; return esp_partition_write(sl_part, a, p, n) != ESP_OK; }
static int sl_er(void *c, uint32_t a) { (void)c; return esp_partition_erase_range(sl_part, a, SL_SECT) != ESP_OK; }
/* the status lines of this start's first 30 s: a new session (an automatic test makes one) begins with them */
#define BOOT_CAP 6144u
#define BOOT_HEAD "---- from this start of the box ----\n"
static char *boot_txt;
static volatile size_t boot_n;
static void sl_back(void *c, const char *p, uint32_t n) { (void)c; session_put(p, n); }

void session_clear(void) {
    if (!sess) return;
    xSemaphoreTake(sess_lock, portMAX_DELAY); sess_wr = 0; sess_flushed = 0; sess_clear_flash = sl_part != NULL; xSemaphoreGive(sess_lock);
    if (boot_n) {                                        /* why the box started (a crash report too) stays */
        session_put(BOOT_HEAD, sizeof BOOT_HEAD - 1);
        session_put(boot_txt, boot_n);
        session_put("---- the new session ----\n", 26);
    }
}

static void sesslog_task(void *a) {
    (void)a;
    static char b[1024];
    int64_t last_busy_erase = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        bool busy = dc_session_busy();
        xSemaphoreTake(sess_lock, portMAX_DELAY);
        bool clr = sess_clear_flash;
        xSemaphoreGive(sess_lock);
        if (clr) {
            if (busy) sl_forget(&sl);                    /* erasing 128 KB stops the caches ~1 s: not during a call */
            else sl_clear(&sl);
            xSemaphoreTake(sess_lock, portMAX_DELAY); sess_clear_flash = false; xSemaphoreGive(sess_lock);
        }
        for (int pass = 0; pass < (busy ? 1 : 64); pass++) {
            xSemaphoreTake(sess_lock, portMAX_DELAY);
            uint32_t wr = sess_wr, first = wr > SESS_SIZE ? wr - SESS_SIZE : 0;
            if (sess_flushed < first) sess_flushed = first;
            uint32_t n = wr - sess_flushed < sizeof b ? wr - sess_flushed : sizeof b;
            for (uint32_t i = 0; i < n; i++) b[i] = sess[(sess_flushed + i) % SESS_SIZE];
            uint32_t from = sess_flushed;
            xSemaphoreGive(sess_lock);
            if (!n) break;
            int64_t now = esp_timer_get_time();
            bool may_erase = !busy || now - last_busy_erase > 30LL * 1000000;
            bool pre = sl.ahead > 0, had = sl.have; uint32_t seq0 = sl.seq;
            uint32_t k = sl_append(&sl, b, n, may_erase);
            if (busy && (sl.seq != seq0 || sl.have != had) && !pre) last_busy_erase = now;   /* it erased a sector */
            xSemaphoreTake(sess_lock, portMAX_DELAY);
            if (sess_flushed == from) sess_flushed += k;   /* unless "New session" came meanwhile */
            xSemaphoreGive(sess_lock);
            if (k < n) break;
        }
        /* room for the next session: 48 KB erased ahead (96 KB when an automatic test is armed: it clears the log
           anyway), one sector a second, not while the Dreamcast reads the virtual SD card */
        if (!busy && !vcard_in_use()) sl_prepare(&sl, testplan_armed() ? 24 : 12);
    }
}

static void sesslog_init(void) {
    if (!sess) return;
    sl_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, NULL);
    if (!sl_part || sl_part->size < 4 * SL_SECT) { sl_part = NULL; return; }
    sl = (sl_t){ .rd = sl_rd, .wr = sl_wr, .er = sl_er, .nsect = sl_part->size / SL_SECT };
    sl_open(&sl);
    uint32_t got = sl_load(&sl, sl_back, NULL);
    xSemaphoreTake(sess_lock, portMAX_DELAY); sess_flushed = sess_wr; xSemaphoreGive(sess_lock);   /* that text is in flash already */
    if (got) {
        char m[120];
        int k = got >= 2048 ? snprintf(m, sizeof m, "---- the box started again: the %lu KB above are from before, kept in its flash ----\n", (unsigned long)(got >> 10))
                            : snprintf(m, sizeof m, "---- the box started again: the %lu bytes above are from before, kept in its flash ----\n", (unsigned long)got);
        session_put(m, (size_t)k);
    }
    xTaskCreate(sesslog_task, "sesslog", 3072, NULL, 2, NULL);
}
static void session_line(const char *src, const char *text, size_t n) {
    char h[40];
    uint64_t ms = (uint64_t)(esp_timer_get_time() / 1000);
    int k = snprintf(h, sizeof h, "%7lu.%01lu [%s] ", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100), src);
    if (boot_txt && ms < 30000 && k > 0 && src[0] != 's') {      /* not the serial bytes ("ser...") */
        xSemaphoreTake(sess_lock, portMAX_DELAY);
        if (boot_n + (size_t)k + n + 1 <= BOOT_CAP) {
            memcpy(boot_txt + boot_n, h, (size_t)k); memcpy(boot_txt + boot_n + k, text, n);
            boot_txt[boot_n + (size_t)k + n] = '\n'; boot_n += (size_t)k + n + 1;
        }
        xSemaphoreGive(sess_lock);
    }
    if (k > 0) session_put(h, (size_t)k);
    session_put(text, n);
    session_put("\n", 1);
}

void log_add(const char *src, const char *text, size_t n) {
    if (!logi || !logt) return;
    if (n >= LOG_LEN) n = LOG_LEN - 1;
    xSemaphoreTake(log_lock, portMAX_DELAY);
    typeof(logi[0]) *e = &logi[log_next % LOG_N];
    e->num = log_next++;
    e->t_ms = (uint32_t)(esp_timer_get_time() / 1000);
    strlcpy(e->src, src, sizeof e->src);
    e->pos = log_tw; e->len = (uint8_t)n;
    for (size_t i = 0; i < n; i++) logt[(log_tw + i) % LOG_TXT] = text[i];
    log_tw += (uint32_t)n;
    if (crumbs.magic == CRUMB_MAGIC) snprintf(crumbs.line[crumbs.next++ % CRUMB_N], sizeof crumbs.line[0], "[%s] %.*s", src, (int)n, text);
    xSemaphoreGive(log_lock);
    session_line(src, text, n);
    ESP_LOGI(src, "%.*s", (int)n, text);
}

/* JSON array of the lines numbered >= since (oldest first); *next = number to ask for next time */
size_t log_since(uint32_t since, char *out, size_t cap, uint32_t *next) {
    size_t o = 0;
    if (!logi || !logt) { *next = since; return (size_t)snprintf(out, cap, "[]"); }
    out[o++] = '[';
    xSemaphoreTake(log_lock, portMAX_DELAY);
    uint32_t first = log_next > LOG_N ? log_next - LOG_N : 1;
    while (first < log_next && log_tw - logi[first % LOG_N].pos > LOG_TXT) first++;     /* text overwritten */
    if (since < first) since = first;
    uint32_t i = since;
    char t[LOG_LEN];
    for (; i < log_next; i++) {
        typeof(logi[0]) *e = &logi[i % LOG_N];
        if (o + (size_t)e->len * 6 + 64 > cap) break;          /* room for this line, escaped */
        for (size_t k = 0; k < e->len; k++) t[k] = logt[(e->pos + k) % LOG_TXT];
        o += (size_t)snprintf(out + o, cap - o, "%s{\"n\":%lu,\"t\":%lu,\"src\":\"%s\",\"text\":\"",
                              o > 1 ? "," : "", (unsigned long)e->num, (unsigned long)e->t_ms, e->src);
        o += json_escape(out + o, cap - o, t, e->len);
        o += (size_t)snprintf(out + o, cap - o, "\"}");
    }
    *next = i;
    xSemaphoreGive(log_lock);
    o += (size_t)snprintf(out + o, cap - o, "]");
    return o;
}

/* ---- serial monitor: the last 2 KiB of serial bytes, one direction bit per byte. Off by
   default (a switch on the page; off again at restart): its buffer exists only while it is on,
   and while off each call costs one test ---- */
#define MON_SIZE 2048u
static uint8_t *mon_b, *mon_d;                 /* MON_SIZE bytes + MON_SIZE/8 direction bits */
static volatile bool mon_on;
static uint32_t mon_wr;
static SemaphoreHandle_t mon_lock;

bool ser_mon_on(void) { return mon_on; }
/* "keep it on after a restart": the monitor starts on by itself (NVS dcl/mon_keep) */
static bool mon_keep;
bool ser_mon_keep(void) { return mon_keep; }
void ser_mon_set_keep(bool on) {
    mon_keep = on;
    nvs_handle_t h;
    if (nvs_open("dcl", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "mon_keep", on); nvs_commit(h); nvs_close(h); }
    if (on && !mon_on) ser_mon_enable(true);
}
void ser_mon_enable(bool on) {
    xSemaphoreTake(mon_lock, portMAX_DELAY);
    if (on && !mon_b) {
        mon_b = calloc(1, MON_SIZE + MON_SIZE / 8);
        mon_d = mon_b ? mon_b + MON_SIZE : NULL;
        mon_wr = 0;
    } else if (!on && mon_b) { free(mon_b); mon_b = mon_d = NULL; mon_wr = 0; }
    mon_on = mon_b != NULL;
    xSemaphoreGive(mon_lock);
}

/* the serial bytes as text lines for the session file: printable as they are, others as \xNN */
static void sess_ser(bool from_dc, const uint8_t *p, size_t n) {
    static char ln[2][140]; static size_t ll[2];
    static int last = -1;
    int d = from_dc ? 0 : 1;
    if (last >= 0 && last != d && ll[last]) { session_line(last ? "ser>DC" : "serDC>", ln[last], ll[last]); ll[last] = 0; }
    last = d;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c == '\n' || ll[d] > 120) { if (ll[d]) session_line(d ? "ser>DC" : "serDC>", ln[d], ll[d]); ll[d] = 0; if (c == '\n') continue; }
        if (c >= 32 && c < 127 && c != '\\') ln[d][ll[d]++] = (char)c;
        else if (c != '\r') ll[d] += (size_t)snprintf(ln[d] + ll[d], 5, "\\x%02X", c);
    }
}
void ser_mon_add(bool from_dc, const uint8_t *p, size_t n) {
    if (!mon_on) return;
    sess_ser(from_dc, p, n);
    xSemaphoreTake(mon_lock, portMAX_DELAY);
    if (!mon_b) { xSemaphoreGive(mon_lock); return; }
    for (size_t i = 0; i < n; i++, mon_wr++) {
        uint32_t k = mon_wr % MON_SIZE;
        mon_b[k] = p[i];
        if (from_dc) mon_d[k / 8] |= (uint8_t)(1u << (k % 8)); else mon_d[k / 8] &= (uint8_t)~(1u << (k % 8));
    }
    xSemaphoreGive(mon_lock);
}

/* JSON: [{"d":"dc"|"esp","hex":"..."}...] in runs of one direction, bytes >= since */
size_t ser_mon_since(uint32_t since, char *out, size_t cap, uint32_t *next) {
    size_t o = 0;
    out[o++] = '[';
    xSemaphoreTake(mon_lock, portMAX_DELAY);
    if (!mon_b) { xSemaphoreGive(mon_lock); *next = 0; out[o++] = ']'; return o; }
    uint32_t first = mon_wr > MON_SIZE ? mon_wr - MON_SIZE : 0;
    if (since < first || since > mon_wr) since = first;
    uint32_t i = since;
    int dir = -1;
    for (; i < mon_wr && o + 16 < cap; i++) {
        uint32_t k = i % MON_SIZE;
        int d = mon_d[k / 8] >> (k % 8) & 1;
        if (d != dir) {
            if (dir != -1) o += (size_t)snprintf(out + o, cap - o, "\"},");
            o += (size_t)snprintf(out + o, cap - o, "{\"d\":\"%s\",\"hex\":\"", d ? "dc" : "esp");
            dir = d;
        }
        o += (size_t)snprintf(out + o, cap - o, "%02x", mon_b[k]);
    }
    if (dir != -1) o += (size_t)snprintf(out + o, cap - o, "\"}");
    *next = i;
    xSemaphoreGive(mon_lock);
    o += (size_t)snprintf(out + o, cap - o, "]");
    return o;
}

/* a new low of free memory, within a second of it, so the status lines around it say what took
   it (0.5.0.7: PSRAM's lowest was 23 KB at some point before the first report, nothing said when).
   ESP-IDF keeps the exact low; this only notices it moved: every 16 KB below 256 KB of PSRAM, every
   4 KB below 48 KB of internal RAM. */
static void mem_watch(void *arg) {
    (void)arg;
    static size_t ext_logged = (size_t)-1, int_logged = (size_t)-1;
    size_t e = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    if (e < 256 * 1024 && e + 16 * 1024 <= ext_logged) {
        ext_logged = e;
        say_line("memory: PSRAM went down to %u KB free (now %u KB free, largest block %u KB)", (unsigned)(e / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    }
    size_t i = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    if (i < 48 * 1024 && i + 4 * 1024 <= int_logged) {
        int_logged = i;
        say_line("memory: internal RAM went down to %u KB free (now %u KB free, largest block %u KB)", (unsigned)(i / 1024),
                 (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
    }
}

/* memory report: 90 s after start, then every 5 minutes (the box restarts with the Dreamcast:
   sessions are short): how much RAM is left and how much of each task's stack was never used
   (what each stack can safely be cut to). Stacks marked * are in PSRAM. */
static void mem_report(void *arg) {
    (void)arg;
    static const char *const names[] = { "vpn", "dcnow", "dnsd", "ppp_ctl", "link_rx", "link_hello", "portfwd", "pubip",
                                         "dclan", "dc_eth", "usbmodem", "usb_lib", "usb_port", "usbeth", "wired", "dcnet",
                                         "web_dc", "wifiq", "linetest", "tracelog", "sesslog", "leds", "update", "cloudsave",
                                         "tiT", "mdns", "httpd", "esp_timer", "sys_evt", "wifi" };
    char m[LOG_LEN];
    int k = snprintf(m, sizeof m, "memory: internal free %u, largest block %u, lowest ever %u; PSRAM free %u of %u, largest block %u, lowest ever %u",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
    log_add("esp32", m, (size_t)k);
    k = snprintf(m, sizeof m, "unused stack (bytes):");
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        TaskHandle_t t = xTaskGetHandle(names[i]);
        if (!t) continue;
        if (k > (int)sizeof m - 24) { log_add("esp32", m, (size_t)k); k = snprintf(m, sizeof m, "unused stack, more:"); }
        k += snprintf(m + k, sizeof m - (size_t)k, " %s%s %u", names[i], esp_ptr_external_ram(pxTaskGetStackStart(t)) ? "*" : "",
                      (unsigned)uxTaskGetStackHighWaterMark(t));
    }
    log_add("esp32", m, (size_t)k);
}

/* after an update from the page: the new image counts as good once Wi-Fi or the cable link has
   worked for 30 s; until then a crash or restart makes the bootloader go back to the old one */
static esp_timer_handle_t ota_t;
static void ota_check(void *arg) {
    (void)arg;
    static int ok_for;
    esp_timer_handle_t t = ota_t;
    esp_ota_img_states_t stt;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &stt) != ESP_OK || stt != ESP_OTA_IMG_PENDING_VERIFY) { esp_timer_stop(t); return; }
    ok_for = (inet_up() || link_is_up()) ? ok_for + 5 : 0;      /* Wi-Fi or the wired uplink, or the cable */
    if (ok_for < 30) return;
    esp_ota_mark_app_valid_cancel_rollback();
    const char *m = "ESP32 update: the new firmware works; kept";
    log_add("esp32", m, strlen(m));
    esp_timer_stop(t);
}

void app_main(void) {
    log_lock = xSemaphoreCreateMutex();
    sess_lock = xSemaphoreCreateMutex();
    sess = heap_caps_calloc(1, SESS_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   /* PSRAM only: no session file without it */
    boot_txt = ext_alloc(BOOT_CAP);
    sesslog_init();                                  /* the session from before the restart, back from flash */
    logi = ext_alloc(LOG_N * sizeof *logi);
    logt = ext_alloc(LOG_TXT);
    tls_mx = xSemaphoreCreateMutex();
    mon_lock = xSemaphoreCreateMutex();
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    {   /* the serial monitor on from the start when the page asked to keep it */
        nvs_handle_t h; uint8_t v = 0;
        if (nvs_open("dcl", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "mon_keep", &v); nvs_close(h); }
        mon_keep = v; if (v) ser_mon_enable(true);
    }
    bool had = crumbs.magic == CRUMB_MAGIC && crumbs.next <= 1000000u;
    if (had) before = crumbs;
    memset(&crumbs, 0, sizeof crumbs); crumbs.magic = CRUMB_MAGIC;
    snprintf(crumbs.ver, sizeof crumbs.ver, "%s", esp_app_get_description()->version);
    esp_reset_reason_t rr = esp_reset_reason();
    static const char *const rr_txt[] = { [ESP_RST_UNKNOWN] = "unknown", [ESP_RST_POWERON] = "power on", [ESP_RST_EXT] = "reset pin",
        [ESP_RST_SW] = "restarted by the firmware (update, settings)", [ESP_RST_PANIC] = "a CRASH (panic)", [ESP_RST_INT_WDT] = "a CRASH (interrupt watchdog)",
        [ESP_RST_TASK_WDT] = "a CRASH (task watchdog: something hung)", [ESP_RST_WDT] = "a CRASH (watchdog)", [ESP_RST_DEEPSLEEP] = "deep sleep",
        [ESP_RST_BROWNOUT] = "BROWNOUT (the supply voltage dipped)" };
    const char *why = (unsigned)rr < sizeof rr_txt / sizeof rr_txt[0] && rr_txt[rr] ? rr_txt[rr] : "other";
    say_line("DC-PicoLink ESP32 side %s starting; reset: %s",
             esp_app_get_description()->version, why);
    size_t ps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    if (ps) say_line("memory: PSRAM %u KB found: big buffers (Wi-Fi, network, VPN, secure connections) go there", (unsigned)(ps / 1024));
    else say_line("memory: no PSRAM on this board (an ESP32-S3 with 2 MB, e.g. the ESP32-S3FH4R2 SuperMini, has room for more): only the internal 512 KB");
    bool crash = rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT || rr == ESP_RST_BROWNOUT;
    if (crash && panic_txt.magic == PANIC_MAGIC && panic_txt.n) {     /* the crash report, a line at a time (the backtrace is one long line: in pieces) */
        uint32_t n = panic_txt.n < sizeof panic_txt.t ? panic_txt.n : sizeof panic_txt.t;
        char l[150]; size_t k = 0;
        for (uint32_t i = 0; i <= n; i++) {
            char c = i < n ? panic_txt.t[i] : '\n';
            if (c == '\r') continue;
            if (c == '\n' || k == sizeof l - 1) { l[k] = 0; if (k) say_line("crash: %s", l); k = 0; if (c != '\n') l[k++] = c; continue; }
            l[k++] = c;
        }
        const char *cv = had && before.ver[0] ? before.ver : esp_app_get_description()->version;
        say_line("crash: in firmware %s (send these lines: the addresses say where it stopped)", cv);
        if (strcmp(cv, esp_app_get_description()->version))
            say_line("crash: the new firmware %s crashed while starting; the ESP32 went back to %s", cv, esp_app_get_description()->version);
    }
    panic_txt.magic = 0;
    if (crash && had) {
        uint32_t k = before.next < CRUMB_N ? before.next : CRUMB_N;
        say_line("the last %lu status lines before the restart:", (unsigned long)k);
        for (uint32_t i = before.next - k; i < before.next; i++) say_line("  before: %s", before.line[i % CRUMB_N]);
    }
    usbmodem_start();                /* first: the USB host needs internal DMA memory before Wi-Fi and the rest take it */
    tracelog_init();                 /* before the link: the first bytes of a session are logged too */
    wifi_start();
    link_start();
    ppp_srv_start();
    dc_eth_start();
    burst_start();
    wired_start();
    vpn_start();
    dpbba_start();
    leds_start();                   /* DC99-patched games ask whether a DreamPi is in the path */
    pubip_start();
    netlink_start();
    dclan_start();
    portfwd_start();
    cloudsave_start();              /* before the page: its handlers use the store's lock */
    vcard_start();
    sdfs_start();
    web_start();
    tracelog_start();
    update_init();
    const esp_timer_create_args_t oa = { .callback = ota_check, .name = "otachk" };
    if (esp_timer_create(&oa, &ota_t) == ESP_OK) esp_timer_start_periodic(ota_t, 5ULL * 1000000);
    static esp_timer_handle_t mt;
    const esp_timer_create_args_t ma = { .callback = mem_report, .name = "memrep" };
    if (esp_timer_create(&ma, &mt) == ESP_OK) esp_timer_start_periodic(mt, 5ULL * 60 * 1000000);
    static esp_timer_handle_t m1;
    const esp_timer_create_args_t m1a = { .callback = mem_report, .name = "memrep1" };
    if (esp_timer_create(&m1a, &m1) == ESP_OK) esp_timer_start_once(m1, 90ULL * 1000000);
    static esp_timer_handle_t mw;
    const esp_timer_create_args_t mwa = { .callback = mem_watch, .name = "memwatch" };
    if (esp_timer_create(&mwa, &mw) == ESP_OK) esp_timer_start_periodic(mw, 1000000);
}
