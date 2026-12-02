# QNX-PLC build.
#   make        cross-build for QNX 8.0 (source ~/qnx800/qnxsdp-env.sh first)
#   make test   build and run the host unit tests with the native compiler
#   make clean

QCC    ?= qcc
QARCH  ?= gcc_ntox86_64
HOSTCC ?= cc

CFLAGS := -O2 -g -Wall -Wextra -std=gnu11 -Isrc/common
QBUILD := build/$(QARCH)
HBUILD := build/host

COMMON := src/common/jitter.c
HEADERS := src/common/jitter.h

all: $(QBUILD)/plc-scan

$(QBUILD)/plc-scan: src/scan/main.c $(COMMON) $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ src/scan/main.c $(COMMON) -lm

test: $(HBUILD)/test_jitter
	./$(HBUILD)/test_jitter

$(HBUILD)/test_jitter: tests/test_jitter.c $(COMMON) $(HEADERS) | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_jitter.c $(COMMON) -lm

$(QBUILD) $(HBUILD):
	mkdir -p $@

clean:
	rm -rf build

.PHONY: all test clean
