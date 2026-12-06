/*
 * Offline replay: runs the line controller (as the RP2350 would) on a
 * recorded 8 kHz 16-bit mono WAV of the line input, prints every event and
 * modem state change, and writes what we would have transmitted.
 *
 * usage: replay input.wav [output_tx.wav] [--clean] [--tx recorded_tx.wav [--echo-delay N]] [--offhook-at s]
 *
 * The far modem in the recording reacted to the original transmission, not to
 * this replay's, so this is for checking the receive side: dial tone/DTMF
 * detection, carrier detect, handshake detection, equalizer convergence, data.
 *
 * For V.32bis captures, replay the *_clean.wav file with --clean: it is what the
 * receiver saw after the board's echo canceller, so the replay disables its own.
 * This is the reliable way to replay V.32bis.
 *
 * Fallback for V.32bis (same-band full duplex): the raw recording contains the echo of
 * what the board sent during the real call. Pass the matching *_tx.wav from
 * capture.py with --tx: that echo is removed offline first (adaptive filter,
 * several passes), so the replayed receiver sees what the real one saw. Give
 * the echo delay from the "echo delay N" line in the events file; without it
 * a best-effort search is used, which tones at the start of a call can fool.
 */
#include "../lib/linectl.h"
#include "../lib/echo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static long now;

static void on_event(void *u, line_event_t ev, int arg, const char *str)
{
    static const char *names[] = { "OFFHOOK", "ONHOOK", "DIGIT", "DIALED", "ANSWERING", "CONNECT", "NO_CARRIER", "STATE" };
    printf("%8.3f  %-10s", now / 8000.0, names[ev]);
    if (ev == LEV_DIGIT) printf(" %c", arg);
    else if (ev == LEV_CONNECT) printf(" %d bit/s", arg);
    else if (str) printf(" %s", str);
    printf("\n");
}

static int16_t *read_wav(const char *path, long *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fprintf(stderr, "%s: not a WAV file\n", path);
        fclose(f);
        return NULL;
    }
    int16_t *pcm = NULL;
    for (;;) {
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8) break;
        uint32_t len = ch[4] | (ch[5] << 8) | (ch[6] << 16) | ((uint32_t)ch[7] << 24);
        if (!memcmp(ch, "fmt ", 4)) {
            uint8_t fmt[40] = { 0 };
            if (fread(fmt, 1, len < 40 ? len : 40, f) == 0) break;
            if (len > 40) fseek(f, len - 40, SEEK_CUR);
            int chans = fmt[2] | (fmt[3] << 8), rate = fmt[4] | (fmt[5] << 8) | (fmt[6] << 16), bits = fmt[14];
            if (chans != 1 || rate != 8000 || bits != 16) {
                fprintf(stderr, "need 8000 Hz 16-bit mono (got %d ch, %d Hz, %d bit)\n", chans, rate, bits);
                fclose(f);
                return NULL;
            }
        } else if (!memcmp(ch, "data", 4)) {
            pcm = malloc(len);
            *n = (long)(fread(pcm, 1, len, f) / 2);
            break;
        } else {
            fseek(f, len + (len & 1), SEEK_CUR);
        }
    }
    fclose(f);
    return pcm;
}

static void write_wav(const char *path, const int16_t *pcm, long n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t data = (uint32_t)n * 2, riff = 36 + data, rate = 8000, br = 16000;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    uint32_t fl = 16; uint16_t pcmfmt = 1, ch = 1, align = 2, bits = 16;
    fwrite(&fl, 4, 1, f); fwrite(&pcmfmt, 2, 1, f); fwrite(&ch, 2, 1, f);
    fwrite(&rate, 4, 1, f); fwrite(&br, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(pcm, 2, (size_t)n, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s input_rx.wav [output_tx.wav] [--offhook-at s]\n", argv[0]); return 2; }
    const char *out = NULL, *txin = NULL;
    int echo_delay = -1;      /* from the "echo delay N" event in the capture's events file */
    bool clean_input = false; /* input is already echo-cancelled (*_clean.wav) */
    double offhook_at = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--offhook-at") && i + 1 < argc) offhook_at = atof(argv[++i]);
        else if (!strcmp(argv[i], "--tx") && i + 1 < argc) txin = argv[++i];
        else if (!strcmp(argv[i], "--echo-delay") && i + 1 < argc) echo_delay = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--clean")) clean_input = true;
        else out = argv[i];
    }
    long n = 0;
    int16_t *rx = read_wav(argv[1], &n);
    if (!rx) return 1;
    if (txin) {
        long nt = 0;
        int16_t *rtx = read_wav(txin, &nt);
        if (!rtx) return 1;
        if (nt < n) n = nt;
        /* Offline echo removal. Tones at the start of a call defeat a plain
         * cross-correlation, so try each bulk-delay window (64-tap windows
         * covering 0..511 samples) and keep the one that removes the most
         * energy. Then converge, fine-tune with a small step (adapting while
         * the far end talks adds noise of about mu/2 of its power), and
         * produce the output with the canceller frozen. */
        static echo_t ec;
        int best_bulk = 0;
        double best_res = -1;
        if (echo_delay >= 0) {
            best_bulk = echo_delay > 8 ? echo_delay - 8 : 0;
            if (best_bulk > EC_MAX_BULK - EC_TAPS) best_bulk = EC_MAX_BULK - EC_TAPS;
        } else for (int bulk = 0; bulk <= EC_MAX_BULK - EC_TAPS; bulk += EC_TAPS / 2) {
            ec_init(&ec, bulk);
            ec_set_mu(&ec, 0.02f);
            for (long i = 0; i < n; i++) ec_process(&ec, rtx[i], rx[i]);
            ec_set_mu(&ec, 0.0f);                       /* score with frozen taps */
            double res = 0;
            for (long i = 0; i < n; i++) { float e = ec_process(&ec, rtx[i], rx[i]); res += (double)e * e; }
            if (best_res < 0 || res < best_res) { best_res = res; best_bulk = bulk; }
        }
        ec_init(&ec, best_bulk);
        /* the far end talks over most of the call, so converge slowly over
         * several passes (offline there is no hurry), then freeze */
        static const float mus[6] = { 0.02f, 0.005f, 0.005f, 0.001f, 0.001f, 0.0f };
        double ein = 0, eout = 0;
        for (int pass = 0; pass < 6; pass++) {
            ec_set_mu(&ec, mus[pass]);
            for (long i = 0; i < n; i++) {
                float e = ec_process(&ec, rtx[i], rx[i]);
                if (pass == 5) { ein += (double)rx[i] * rx[i]; eout += (double)e * e; rx[i] = dsp_sat16(e); }
            }
        }
        printf("echo removed offline: bulk delay %d samples, %.1f dB of energy removed\n",
               best_bulk, eout > 0 ? 10.0 * log10(ein / eout) : 0.0);
        free(rtx);
    }
    int16_t *tx = calloc((size_t)n + 40, sizeof(int16_t));

    static line_t line;
    line_config_t cfg;
    line_config_defaults(&cfg);
    cfg.event = on_event;
    if (clean_input) cfg.echo_bulk = -2;
    line_init(&line, &cfg);

    long rx_bytes = 0;
    for (now = 0; now + 40 <= n; now += 40) {
        line_process(&line, rx + now, tx + now, 40, now >= (long)(offhook_at * 8000));
        uint8_t b[64];
        size_t k;
        while ((k = line_read(&line, b, sizeof b)) > 0) {
            for (size_t i = 0; i < k; i++) {
                if (rx_bytes < 512) printf(b[i] >= 32 && b[i] < 127 ? "%c" : "\\x%02x", b[i]);
                rx_bytes++;
            }
        }
    }
    if (line.modulation == 32)
        printf("\n%.1f s replayed, final state %s, V.32bis %s %d bit/s, rx mse %.3f, %ld bytes received\n",
               n / 8000.0, line_state_name(line.state), v32_state_name(line.v32.state), line.v32.rate, line.v32.d.mse, rx_bytes);
    else
        printf("\n%.1f s replayed, final state %s, V.22bis %s, rx mse %.3f, %ld bytes received\n",
               n / 8000.0, line_state_name(line.state), v22_state_name(line.modem.state), line.modem.rx.mse, rx_bytes);
    if (out) write_wav(out, tx, n);
    return 0;
}
