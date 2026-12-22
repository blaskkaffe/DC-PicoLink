# Found in other projects

* **KallistiOS, `kallistios-modem-dial.patch`** (2026-12-22, against 368a2eb): `modem_dial` loses one digit of
  every number. It switches the "buffer empty" interrupt on before it writes the first digit: the buffer is
  empty, so the interrupt writes the second digit at once and the first goes over it. A two-digit number never
  sends its second digit (`length > 1` is tested after the first was taken out). Read from the source and
  replayed in a model; the box heard 111 as 11. Not tried on a Dreamcast yet; not reported yet.
* **KallistiOS, `scif.c`** (2026-12-22): the reader's `rb_cnt--` is not protected from the interrupt's `rb_cnt++`;
  see DEVLOG "serial above 500k". Not reported yet (waits for the test run).
