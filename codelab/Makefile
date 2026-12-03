# The codelab programs, for QNX 8.0 on x86_64. Source the SDP first:
#   source ~/qnx800/qnxsdp-env.sh && make
# For a Raspberry Pi 4 or another 64-bit Arm target: make ARCH=gcc_ntoaarch64le

QCC    ?= qcc
ARCH   ?= gcc_ntox86_64
CFLAGS := -O2 -g -Wall -Wextra -std=gnu11
OUT    := build/$(ARCH)

all: $(OUT)/tick $(OUT)/safeout $(OUT)/ctl

$(OUT)/%: %.c safeout.h | $(OUT)
	$(QCC) -V$(ARCH) $(CFLAGS) -o $@ $<

$(OUT):
	mkdir -p $@

clean:
	rm -rf build

.PHONY: all clean
