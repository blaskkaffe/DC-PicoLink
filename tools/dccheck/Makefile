# KOS build: source the KOS environment (environ.sh), then `make`. Needs KOS's libppp and
# libkosfat addons (built with KOS). Host test of the report and QR code: `make test`.
TARGET = dccheck.elf
OBJS = dccheck.o qrcodegen.o

DCC_BUILD ?= $(shell date +%Y%m%d-%H%M%S)
KOS_CFLAGS += -DDCC_BUILD_ID=$(shell printf %s '$(DCC_BUILD)' | tr -c 'A-Za-z0-9._-' _)

all: $(TARGET)

include $(KOS_BASE)/Makefile.rules

$(TARGET): $(OBJS)
	kos-cc -o $(TARGET) $(OBJS) -lppp -lkosfat

clean:
	-rm -f $(TARGET) $(OBJS)

test: test_report.c report.h qrcodegen.c
	gcc -O1 -Wall -I. test_report.c qrcodegen.c -o test_report && ./test_report
