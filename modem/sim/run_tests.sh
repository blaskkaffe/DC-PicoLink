#!/bin/bash
# Regression suite: V.22bis modem-to-modem matrix, stress runs, long run and
# end-to-end calls. Exits non-zero if anything fails.
FW_ARG=${1:+$(cd "$1" && pwd)}
cd "$(dirname "$0")/.."
B=build
fail=0

echo "== V.22bis matrix (SNR x clock offset x echo x rate combination)"
pass=0; total=0
for snr in 60 35 25; do for ppm in 0 100 -100; do for echo in -100 -12 -6; do
  for rates in "2400 2400" "1200 2400" "2400 1200"; do
    total=$((total+1))
    if $B/test_v22 $snr $ppm $echo $rates 12 >/dev/null; then pass=$((pass+1));
    else echo "  FAIL snr=$snr ppm=$ppm echo=$echo rates=$rates"; fi
done; done; done; done
echo "  $pass / $total"
[ $pass -eq $total ] || fail=1

echo "== stress (5 conditions x 10 noise seeds)"
pass=0; total=0
for seed in $(seq 1 10); do
  for c in "30 200 -6 2400 2400 20 6" "35 100 -10 2400 2400 20 30" \
           "18 100 -10 1200 1200 20 6" "40 -200 -3 2400 2400 20 10" "28 150 -6 2400 2400 20 6"; do
    total=$((total+1))
    if $B/test_v22 $c $seed >/dev/null; then pass=$((pass+1)); else echo "  FAIL $c seed $seed"; fi
  done
done
echo "  $pass / $total"
[ $pass -eq $total ] || fail=1

echo "== 5 minute call, 30 dB SNR, 100 ppm"
$B/test_v22 30 100 -6 2400 2400 300 6 | tail -3 | sed 's/^/  /'
$B/test_v22 30 100 -6 2400 2400 300 6 >/dev/null || fail=1

echo "== V.32bis matrix (SNR x clock offset x echo level x echo delay), 14400 offered"
pass=0; total=0
for snr in 45 38 32; do for ppm in 0 100 -100; do for echo in -100 -12 -6; do for d in 60 200; do
  total=$((total+1))
  if $B/test_v32 $snr $ppm $echo 14400 14400 12 6 1 $d >/dev/null; then pass=$((pass+1));
  else echo "  FAIL snr=$snr ppm=$ppm echo=$echo delay=$d"; fi
done; done; done; done
echo "  $pass / $total"
[ $pass -eq $total ] || fail=1

echo "== V.32bis rate negotiation and fallback on poor lines"
for c in "40 50 -10 14400 9600:9600" "40 50 -10 12000 7200:7200" "40 50 -10 4800 14400:4800" \
         "26 100 -10 14400 14400:9600|12000" "15 100 -10 14400 14400:4800"; do
  args=${c%%:*}; want=${c##*:}
  out=$($B/test_v32 $args 15 6 1 200); got=$(echo "$out" | grep -oE "^rate [0-9]+" | awk '{print $2}')
  ok=$(echo "$out" | tail -1)
  if [ "$ok" = PASS ] && echo "$got" | grep -qxE "$want"; then echo "  $args -> $got PASS"; else echo "  $args -> $got (want $want) $ok"; fail=1; fi
done

echo "== V.32bis stress (5 conditions x 10 noise seeds)"
pass=0; total=0
for seed in $(seq 1 10); do
  for c in "30 150 -8 14400 14400 15 6" "28 -200 -10 14400 14400 15 10" "35 100 -6 14400 14400 15 20" \
           "22 100 -10 14400 14400 15 6" "40 -150 -4 14400 14400 15 3"; do
    total=$((total+1))
    if $B/test_v32 $c $seed 250 >/dev/null; then pass=$((pass+1)); else echo "  FAIL $c seed $seed"; fi
  done
done
echo "  $pass / $total"
[ $pass -eq $total ] || fail=1

echo "== V.32bis 5 minute call at 14400"
$B/test_v32 33 100 -8 14400 14400 300 6 3 200 | grep -E "errors|^rate" | sed 's/^/  /'
$B/test_v32 33 100 -8 14400 14400 300 6 3 200 >/dev/null || fail=1

echo "== V.8 negotiation (caller mods, answer mods, SNR, echo)"
for c in "7 7 35 -10" "7 6 35 -10" "6 4 35 -10" "4 6 30 -10" "7 6 15 -10" "7 6 12 -6" "7 6 30 0" "1 6 35 -10"; do
  r=$($B/test_v8 $c | tail -1); echo "  $c: ${r##*: }"; echo "$r" | grep -q PASS || fail=1
done

echo "== V.34 Phase 2: INFO0/INFO1 framing, CRC and full-duplex DPSK (SNR, echo, ppm)"
for c in "30 -10 100" "15 -6 100" "20 0 -200" "40 -3 0"; do
  r=$($B/test_v34_info $c | tail -1); echo "  $c: $r"; [ "$r" = PASS ] || fail=1
done

echo "== V.34 data path: framing, shell mapping, trellis, precoder against spandsp's tables"
r=$($B/test_v34_data | tail -1); echo "  $r"; echo "$r" | grep -q PASS || fail=1

echo "== V.34 loopback, up to 2800 baud (default): rate falls with SNR, no frame errors (SNR ppm echo:min rate)"
prev=99999
for c in "40 200 -20:21600" "35 -200 -20:19200" "30 100 -10:14400" "27 0 -20:12000" "25 100 -20:9600" \
         "22 -100 -20:7200" "20 200 -20:7200" "18 100 -6:4800" "15 0 -20:2400"; do
  args=${c%%:*}; want=${c##*:}; set -- $args
  out=$($B/test_v34 $1 $2 33600 $3); got=$(echo "$out" | grep -oE "^rate [0-9]+" | awk '{print $2}'); ok=$(echo "$out" | tail -1)
  bad=$(echo "$out" | grep -oE "bad frames [0-9]+ / [0-9]+" | grep -vx "bad frames 0 / 0")
  if [ "$ok" = PASS ] && [ -z "$bad" ] && [ "${got:-0}" -ge "$want" ] && [ "${got:-0}" -le "$prev" ]; then echo "  $args -> $got PASS"
  else echo "  $args -> $got (want >= $want, <= $prev) $ok $bad"; fail=1; fi
  prev=${got:-0}
done
echo "== V.34 loopback, rate pinned by the caller (AT+MS max)"
for c in "40 50 9600 -20:9600" "40 50 2400 -20:2400" "40 -50 16800 -10:16800"; do
  args=${c%%:*}; want=${c##*:}
  out=$($B/test_v34 $args); got=$(echo "$out" | grep -oE "^rate [0-9]+" | awk '{print $2}'); ok=$(echo "$out" | tail -1)
  if [ "$ok" = PASS ] && [ "$got" = "$want" ]; then echo "  $args -> $got PASS"; else echo "  $args -> $got (want $want) $ok"; fail=1; fi
done

echo "== V.34 long runs: 30 s of continuous data both ways, byte-exact (SNR ppm max echo)"
for c in "40 50 33600 -20" "40 -100 14400 -4" "28 100 33600 -10"; do   # (200 ppm for 36 s outruns the channel's 60-sample delay)
  out=$(LONG=30 $B/test_v34 $c); r=$(echo "$out" | tail -1); l=$(echo "$out" | grep "^long run" | sed 's/long run: //'); g=$(echo "$out" | grep -oE "^rate [0-9]+")
  echo "  $c: $r ($g; $l)"; [ "$r" = PASS ] || fail=1
done

echo "== end-to-end calls (fake Dreamcast with V.32bis / V.22bis only / V.8)"
for a in "dtmf 40 50 - v32" "pulse 40 -50 - v32" "blind 40 50 - v32" "dtmf 25 150 - v32" \
         "dtmf 40 50 - v22" "pulse 25 -150 - v22" "blind 30 100 - v22" \
         "dtmf 40 50 - v32 v8" "pulse 30 -100 - v32 v8" "dtmf 40 50 - v32 v8line" "dtmf 40 50 - v22 v8line"; do
  r=$($B/test_e2e $a | tail -1); echo "  $a: $r"; [ "$r" = PASS ] || fail=1
done

echo "== capture + replay (simulated V.32bis call, replayed from the echo-cancelled tap)"
$B/test_e2e dtmf 35 80 /tmp/dcm_replay.raw v32 >/dev/null
python3 - <<'PY'
import wave
for src, dst in (("/tmp/dcm_replay.raw.clean", "/tmp/dcm_replay_clean.wav"),):
    d = open(src, "rb").read(); w = wave.open(dst, "wb")
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000); w.writeframes(d); w.close()
PY
out=$($B/replay /tmp/dcm_replay_clean.wav --clean --offhook-at 0.5)
if echo "$out" | grep -q "CONNECT    14400" && echo "$out" | grep -q "Hello from the Dreamcast"; then echo "  PASS"; else echo "  FAIL"; fail=1; fi

echo "== system smoke test (hardware models, link, ESP queues, game traffic, download, redial, line cut)"
for v in "v32" "v22" "v32 v8"; do
  r=$($B/smoke_system $v 2>/dev/null | tail -1); echo "  $v: $r"; [ "$r" = PASS ] || fail=1
done

echo "== link framing"
r=$($B/test_link | tail -1); echo "  $r"; [ "$r" = PASS ] || fail=1

echo "== USB modem build: PWM/ADC front end"
r=$($B/test_pwmfe | tail -1); echo "  $r"; [ "$r" = PASS ] || fail=1
echo "== USB modem build: AT commands (read back with PicoLink's own parsers)"
r=$($B/test_atmodem | tail -1); echo "  $r"; [ "$r" = PASS ] || fail=1
echo "== USB modem build: host + AT + line + PWM/ADC + no-hybrid line + Dreamcast"
for a in "dreampi v32 40 50" "picolink v32 40 -50" "dreampi v32 30 100" "dreampi v22 30 -100" \
         "picolink v22 40 100" "dreampi v32 35 -100 pulse" \
         "dreampi v34 40 50" "picolink v34 40 -50" "dreampi v34 40 -25" "dreampi v34 30 -100" "dreampi v34 25 100"; do
  o=$($B/test_usbmodem $a); r=$(echo "$o" | tail -1); c=$(echo "$o" | grep -o "CONNECT [0-9]*," | head -1)
  echo "  $a: $r ${c%,}"; [ "$r" = PASS ] || fail=1
done

echo "== USB modem build, V.34 with 4000 bytes echoed through the host (catches rare bit errors)"
for a in "dreampi v34 40 0" "dreampi v34 40 50" "picolink v34 35 -200"; do
  o=$(LONGPAY=1 $B/test_usbmodem $a); r=$(echo "$o" | tail -1); c=$(echo "$o" | grep -o "CONNECT [0-9]*," | head -1)
  echo "  $a: $r ${c%,}"; [ "$r" = PASS ] || fail=1
done

echo "== pin map (RP2350-Zero in PicoLink's zero-stack)"
r=$($B/test_pinmap | tail -1); echo "  $r"; [ "$r" = "pin map OK" ] || fail=1

# The PIO UART check needs the RP2350 firmware's generated header:
#   sim/run_tests.sh <rp2350-build-dir>   (or RP2350_BUILD=<dir>)
FW=${FW_ARG:-$RP2350_BUILD}
echo "== link PIO UART (cycle-level, real opcodes)"
if [ -n "$FW" ] && [ -f "$FW/link_uart.pio.h" ]; then
  r=$(python3 -I sim/pio_uart_sim.py "$FW/link_uart.pio.h" | tail -1); echo "  $r"
  echo "$r" | grep -qE "^([0-9]+) / \1 checks passed" || fail=1
else
  echo "  skipped (give the RP2350 build dir to run it)"
fi

[ $fail -eq 0 ] && echo "ALL PASS" || echo "SOME TESTS FAILED"
exit $fail
