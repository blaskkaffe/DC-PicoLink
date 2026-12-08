# Host build of the modem library and simulations.
#   make          build tests
#   make test     run the regression suite
#   make bench    measure CPU cost per second of audio on this machine

CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter -std=c11
LIB_SRC := lib/dsp.c lib/tones.c lib/async.c lib/v22bis.c lib/v32bis.c lib/echo.c lib/fsk.c lib/v8.c lib/v34_info.c lib/linectl.c lib/link.c lib/pwmfe.c lib/atmodem.c lib/v34_data.c lib/v34.c
BUILD   := build

all: $(BUILD)/smoke_system $(BUILD)/test_v22 $(BUILD)/test_v32 $(BUILD)/test_v8 $(BUILD)/test_v34_info $(BUILD)/test_e2e $(BUILD)/test_link $(BUILD)/bench $(BUILD)/replay $(BUILD)/test_pinmap $(BUILD)/test_pwmfe $(BUILD)/test_atmodem $(BUILD)/test_usbmodem $(BUILD)/virtual_bench $(BUILD)/test_v34_data $(BUILD)/test_v34

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_v22: sim/test_v22.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_v32: sim/test_v32.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_v8: sim/test_v8.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_v34_info: sim/test_v34_info.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# Optional: also check the V.34 CRC against spandsp's own code.
#   make oracle SPANDSP=/path/to/spandsp/src
oracle: | $(BUILD)
	$(CC) -O2 -DHAVE_STDBOOL_H -DHAVE_INTTYPES_H -DHAVE_STDINT_H -DHAVE_STDLIB_H -DHAVE_STRING_H -I$(SPANDSP) -c $(SPANDSP)/crc.c -o $(BUILD)/sp_crc.o
	$(CC) -O2 -DWITH_SPANDSP_ORACLE -o $(BUILD)/test_v34_info_oracle sim/test_v34_info.c sim/channel.c lib/dsp.c lib/v34_info.c $(BUILD)/sp_crc.o -lm
	./$(BUILD)/test_v34_info_oracle

$(BUILD)/smoke_system: sim/smoke_system.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_e2e: sim/test_e2e.c sim/fake_dc.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_link: sim/test_link.c lib/link.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

$(BUILD)/test_pinmap: sim/test_pinmap.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^

$(BUILD)/test_pwmfe: sim/test_pwmfe.c sim/channel.c lib/pwmfe.c lib/dsp.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_atmodem: sim/test_atmodem.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_v34_data: sim/test_v34_data.c sim/channel.c lib/v34_data.c lib/dsp.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/test_v34: sim/test_v34.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/virtual_bench: sim/virtual_bench.c sim/fake_dc.c sim/line_model.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

# tools/linetest.py against the simulated bench, in real time (about 3 minutes; needs pyserial)
linetest-sim: $(BUILD)/virtual_bench
	./sim/linetest_sim.sh

$(BUILD)/test_usbmodem: sim/test_usbmodem.c sim/fake_dc.c sim/line_model.c sim/channel.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/replay: sim/replay.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

$(BUILD)/bench: sim/bench.c $(LIB_SRC) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $^ -lm

test: all
	./sim/run_tests.sh

bench: $(BUILD)/bench
	./$(BUILD)/bench

clean:
	rm -rf $(BUILD)

.PHONY: all test bench clean oracle
