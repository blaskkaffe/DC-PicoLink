#!/bin/bash
# Host-side tests: tools/run-tests.sh [firmware-build-dir]
# Without a build dir only the C model tests run; with one, the PIO simulations also
# run against that build's assembled W5500 program (w5500_spi.pio.h).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cd "$here/../firmware"
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
fail=0
for t in test_w5500 test_w5500_recv test_sd test_sd_detect test_sense test_pubip test_baud test_link test_hayes test_pppout test_hdlc test_ipfilter test_dns test_serq test_ethsrc test_ipplan test_serq_sim test_vpnpick test_link_spi test_link_test test_usbmodem test_dcnet test_dcneteth test_netlink test_sdcard test_sd_slot test_sesslog test_sesssum test_sdsource test_wifiq test_usbeth test_dclan test_ethtrace test_serial_sim test_uf2 test_wifiscan test_pinmap test_callend test_usbnet test_dnscache test_dpbba test_dnsredir test_dcfix test_leds test_board test_tracelog test_fwup test_update test_savestore test_cloudsave test_svmucloud test_playing test_httpclose test_w5500_defer test_deadline test_redact test_w5_miso; do
    if gcc -O1 -Wall -Wno-unused-variable -Wno-unused-function -I. "tests/$t.c" -lm -o "$out/$t" && "$out/$t" > "$out/$t.log"; then
        echo "PASS $t: $(tail -1 "$out/$t.log")"
    else
        echo "FAIL $t"; tail -20 "$out/$t.log" 2>/dev/null; fail=1
    fi
done
# dccheck: the stand-alone Dreamcast test of a DC-PicoLink: syntax check of the program against stub
# headers, then the report and QR code on the host (decoded again when python3 has zxingcpp)
if [ -z "${1:-}" ]; then
dcc=../tools/dccheck
if gcc -fsyntax-only -Wall -Wextra -std=gnu11 -I$dcc/stub -I$dcc $dcc/dccheck.c 2> "$out/dcc.log"; then echo "PASS dccheck KOS-path syntax"; else echo "FAIL dccheck syntax"; cat "$out/dcc.log"; fail=1; fi
if gcc -O1 -Wall -I$dcc $dcc/test_report.c $dcc/qrcodegen.c -o "$out/test_report" && (cd "$out" && ./test_report qr.pgm > rep.log); then
    msg=$(tail -1 "$out/rep.log")
    if python3 -c "import zxingcpp, cv2" 2>/dev/null; then
        if python3 -c "import zxingcpp,cv2,sys; i=cv2.imread('$out/qr.pgm',0); t=open('$out/qr.txt').read(); r=zxingcpp.read_barcodes(i); sys.exit(0 if r and r[0].text==t else 1)"; then msg="$msg; decoded back"; else echo "FAIL dccheck QR does not decode"; fail=1; fi
    fi
    echo "PASS dccheck report: $msg"
else echo "FAIL dccheck report"; cat "$out/rep.log" 2>/dev/null; fail=1; fi
if gcc -O1 -Wall -Wextra -I$dcc $dcc/test_isp.c -o "$out/test_isp" && "$out/test_isp" > "$out/isp.log"; then echo "PASS dccheck ISP settings: $(tail -1 "$out/isp.log")"; else echo "FAIL dccheck ISP settings"; cat "$out/isp.log"; fail=1; fi
fi
# dctest: Dreamcast test tool: syntax check of the KOS path against stub headers, then the Python
# host tool against the host build of the DC program (serial, baud switching, UDP, TCP; ~1 min)
if [ -z "${1:-}" ]; then   # once per CI run: the first call has no build dir
if gcc -fsyntax-only -Wall -I../tools/dctest/stub ../tools/dctest/dctest.c 2> "$out/dc.log"; then echo "PASS dctest KOS-path syntax"; else echo "FAIL dctest syntax"; cat "$out/dc.log"; fail=1; fi
if python3 -I ../tools/dctest/dctest.py selftest --log "$out/dctest.log" --tmp "$out" > "$out/dctest.out" 2>&1; then echo "PASS dctest selftest: $(grep -m1 'tests,' "$out/dctest.out" | sed 's/^\[[^]]*\] //')"; else echo "FAIL dctest selftest"; tail -20 "$out/dctest.out"; fail=1; fi
if python3 -I ../host/linux/tests/test_modemd.py > "$out/modemd.log" 2>&1; then echo "PASS dc-modemd (fake modem on a pty): $(grep -c '^ok' "$out/modemd.log") checks"; else echo "FAIL dc-modemd"; tail -20 "$out/modemd.log"; fail=1; fi
if ../tools/test-dreampi-scripts.sh > "$out/dreampi.log" 2>&1; then cat "$out/dreampi.log"; else echo "FAIL dreampi add-on"; tail -20 "$out/dreampi.log"; fail=1; fi
if ../tools/test-dcusb0-masterfix.sh > "$out/masterfix.log" 2>&1; then echo "PASS dcusb0-masterfix (fake master)"; else echo "FAIL dcusb0-masterfix"; tail -20 "$out/masterfix.log"; fail=1; fi
fi
if [ -n "${1:-}" ]; then
    hdr="$1/w5500_spi.pio.h"
    [ -f "$hdr" ] || { echo "no $hdr: build the firmware first"; exit 1; }
    # the PIO programs at both Dreamcast pin layouts: GPIO2-5 (pico) and moved to GPIO9-12
    # exactly as the zero-stack firmware loads them (dc_pio_reloc.h)
    for base in 2 9; do
        sim=$(DC_PIN_BASE=$base python3 -I tests/pio_sim.py "$hdr")
        pass=$(grep -c '^PASS' <<<"$sim" || true); bad=$(grep -ci '^FAIL\|Traceback' <<<"$sim" || true)
        if [ "$bad" = 0 ] && [ "$pass" -gt 0 ]; then echo "PASS pio_sim (pins from GPIO$base): $pass checks"; else echo "FAIL pio_sim (GPIO$base)"; echo "$sim" | tail -20; fail=1; fi
        if DC_PIN_BASE=$base python3 -I tests/kos_replay.py "$hdr" > "$out/kos.log" 2>&1; then echo "PASS kos_replay (pins from GPIO$base)"; else echo "FAIL kos_replay (GPIO$base)"; tail "$out/kos.log"; fail=1; fi
    done
    if gcc -O1 -Wall -DPICO_NO_HARDWARE=1 -I. -I"$1" tests/test_pio_reloc.c -o "$out/test_pio_reloc" && "$out/test_pio_reloc" > "$out/reloc.log"; then
        echo "PASS test_pio_reloc: $(tail -1 "$out/reloc.log")"; else echo "FAIL test_pio_reloc"; cat "$out/reloc.log"; fail=1; fi
    # the build's .uf2 written the way the ESP32 writes it over USB must give the .bin back
    if [ -f "$1/dc_usb_serial.uf2" ] && [ -f "$1/dc_usb_serial.bin" ]; then
        if gcc -O1 -Wall tests/test_uf2.c -o "$out/test_uf2r" && "$out/test_uf2r" "$1/dc_usb_serial.uf2" "$1/dc_usb_serial.bin" > "$out/uf2r.log"; then
            echo "PASS cable update of this build: $(grep 'the real' "$out/uf2r.log" | cut -c6-)"; else echo "FAIL cable update of this build"; cat "$out/uf2r.log"; fail=1; fi
    fi
fi
# the ESP32-only probe's bit-banged SPI slave (logic only; the probe firmware measures the timing)
if gcc -O2 -Wall -o "$out/test_dcspi_bb" ../esp32/tests/dcspi_bb/test_dcspi_bb.c && "$out/test_dcspi_bb" > "$out/dcspi_bb.log"; then
    echo "PASS test_dcspi_bb: $(tail -1 "$out/dcspi_bb.log")"; else echo "FAIL test_dcspi_bb"; tail "$out/dcspi_bb.log"; fail=1; fi
# SD files over the link (sdlink_model.h) with ESP-IDF's FatFs on top: needs IDF_PATH
if [ -n "${IDF_PATH:-}" ] && [ -f "$IDF_PATH/components/fatfs/src/ff.c" ]; then
    ff="$out/ff"; mkdir -p "$ff"; fs="$IDF_PATH/components/fatfs/src"
    cp "$fs/ff.c" "$fs/ff.h" "$fs/ffunicode.c" "$fs/diskio.h" "$ff/"
    sed -e 's|#include "freertos/FreeRTOS.h"||; s|#include "freertos/semphr.h"||; s|#define FF_FS_REENTRANT\t1|#define FF_FS_REENTRANT\t0|' "$fs/ffconf.h" > "$ff/ffconf.h"
    if gcc -O1 -Wall -I. -I"$ff" -Itests/sdlink_stub tests/test_sdlink.c "$ff/ff.c" "$ff/ffunicode.c" -o "$out/test_sdlink" 2> "$out/sdlink.cc" && "$out/test_sdlink" > "$out/sdlink.log"; then
        echo "PASS test_sdlink: $(tail -1 "$out/sdlink.log")"; else echo "FAIL test_sdlink"; cat "$out/sdlink.cc"; tail "$out/sdlink.log"; fail=1; fi
    for t in vcard vcardlink vcard_live; do        # the virtual SD card: the made-up FAT, the whole way over the link, the card in use while its files go to flash
        if gcc -O1 -Wall -Wno-format-truncation -I. -I"$ff" -Itests/sdlink_stub tests/test_$t.c "$ff/ff.c" "$ff/ffunicode.c" -o "$out/test_$t" 2> "$out/$t.cc" && "$out/test_$t" > "$out/$t.log"; then
            echo "PASS test_$t: $(tail -1 "$out/$t.log")"; else echo "FAIL test_$t"; cat "$out/$t.cc"; tail "$out/$t.log"; fail=1; fi
    done
else echo "SKIP test_sdlink, test_vcard, test_vcardlink (set IDF_PATH for ESP-IDF's FatFs)"; fi
# the ESP32's DCNet connection (dcnet.c as it is) against a made-up DCNet on this computer
if [ -z "${1:-}" ]; then
if "$here/../esp32/tests/run-dcnet-test.sh" > "$out/dcnetc.log" 2>&1; then echo "PASS dcnet.c: $(tail -1 "$out/dcnetc.log")"; else echo "FAIL dcnet.c"; tail -20 "$out/dcnetc.log"; fail=1; fi
fi
# the ESP32's Dreamcast network (dc_eth.c) on ESP-IDF's own lwIP, NAPT and DHCP server: needs IDF_PATH
if [ -n "${IDF_PATH:-}" ] && [ -f "$IDF_PATH/components/lwip/apps/dhcpserver/dhcpserver.c" ]; then
    if "$here/../esp32/tests/run-dcside-test.sh" > "$out/dcside.log" 2>&1; then echo "PASS dcside network: $(tail -1 "$out/dcside.log")"; else echo "FAIL dcside network"; tail -20 "$out/dcside.log"; fail=1; fi
else echo "SKIP dcside network (set IDF_PATH for ESP-IDF's lwIP)"; fi
# the ESP32 web page's script must parse (a bad escape leaves the page at "link: ?")
"$here/check-web-page.sh" || fail=1
exit $fail
