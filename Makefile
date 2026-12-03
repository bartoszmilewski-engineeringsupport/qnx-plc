# QNX-PLC build.
#   make        cross-build for QNX 8.0 (source ~/qnx800/qnxsdp-env.sh first)
#   make test   build and run the host unit tests with the native compiler
#   make clean

QCC    ?= qcc
QARCH  ?= gcc_ntox86_64
HOSTCC ?= cc

CFLAGS := -O2 -g -Wall -Wextra -std=gnu11 -Isrc/common -Itests
QBUILD := build/$(QARCH)
HBUILD := build/host

HEADERS := $(wildcard src/common/*.h)
PROGS   := plc-scan plc-iomgr plc-sim plc-super plc-hmi plc-modbus plc-attack plc-load
TESTS   := test_jitter test_io_image test_conveyor_sim test_conveyor_prog test_supervise test_plc_shm test_hmi_api test_modbus \
           test_plc_access test_rtlog test_net_guard

all: $(addprefix $(QBUILD)/,$(PROGS))

SCAN_SRC := src/scan/main.c src/common/jitter.c src/common/conveyor_prog.c src/common/plc_shm.c src/common/io_image.c \
            src/common/rtlog.c
$(QBUILD)/plc-scan: $(SCAN_SRC) $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ $(SCAN_SRC) -lm

IOMGR_SRC := src/iomgr/main.c src/common/io_image.c src/common/plc_access.c src/common/rtlog.c
$(QBUILD)/plc-iomgr: $(IOMGR_SRC) $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ $(IOMGR_SRC) -lsecpol

$(QBUILD)/plc-sim: src/sim/main.c src/common/conveyor_sim.c src/common/plc_shm.c $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ src/sim/main.c src/common/conveyor_sim.c src/common/plc_shm.c -lm

HMI_SRC := src/hmi/main.c src/common/hmi_api.c src/common/io_image.c src/common/conveyor_prog.c src/common/plc_shm.c \
           src/common/net_guard.c
$(QBUILD)/plc-hmi: $(HMI_SRC) $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ $(HMI_SRC) -lsocket

MODBUS_SRC := src/modbus/main.c src/common/modbus.c src/common/hmi_api.c src/common/io_image.c src/common/plc_access.c \
              src/common/conveyor_prog.c src/common/plc_shm.c src/common/net_guard.c
$(QBUILD)/plc-modbus: $(MODBUS_SRC) $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ $(MODBUS_SRC) -lsocket

$(QBUILD)/plc-super: src/super/main.c src/common/supervise.c src/common/plc_access.c $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ src/super/main.c src/common/supervise.c src/common/plc_access.c -lsecpol

$(QBUILD)/plc-attack: src/attack/main.c $(HEADERS) | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ src/attack/main.c

$(QBUILD)/plc-load: src/load/main.c | $(QBUILD)
	$(QCC) -V$(QARCH) $(CFLAGS) -o $@ src/load/main.c

test: $(addprefix $(HBUILD)/,$(TESTS))
	@for t in $^; do ./$$t || exit 1; done

$(HBUILD)/test_jitter: tests/test_jitter.c src/common/jitter.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_jitter.c src/common/jitter.c -lm

$(HBUILD)/test_io_image: tests/test_io_image.c src/common/io_image.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_io_image.c src/common/io_image.c

$(HBUILD)/test_conveyor_sim: tests/test_conveyor_sim.c src/common/conveyor_sim.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_conveyor_sim.c src/common/conveyor_sim.c -lm

$(HBUILD)/test_conveyor_prog: tests/test_conveyor_prog.c src/common/conveyor_prog.c src/common/conveyor_sim.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_conveyor_prog.c src/common/conveyor_prog.c src/common/conveyor_sim.c -lm

$(HBUILD)/test_supervise: tests/test_supervise.c src/common/supervise.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_supervise.c src/common/supervise.c

$(HBUILD)/test_plc_shm: tests/test_plc_shm.c src/common/plc_shm.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_plc_shm.c src/common/plc_shm.c

$(HBUILD)/test_hmi_api: tests/test_hmi_api.c src/common/hmi_api.c src/common/io_image.c src/common/conveyor_prog.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_hmi_api.c src/common/hmi_api.c src/common/io_image.c src/common/conveyor_prog.c

$(HBUILD)/test_modbus: tests/test_modbus.c src/common/modbus.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_modbus.c src/common/modbus.c

$(HBUILD)/test_plc_access: tests/test_plc_access.c src/common/plc_access.c src/common/hmi_api.c src/common/io_image.c src/common/conveyor_prog.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_plc_access.c src/common/plc_access.c src/common/hmi_api.c src/common/io_image.c src/common/conveyor_prog.c

$(HBUILD)/test_rtlog: tests/test_rtlog.c src/common/rtlog.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -pthread -o $@ tests/test_rtlog.c src/common/rtlog.c

$(HBUILD)/test_net_guard: tests/test_net_guard.c src/common/net_guard.c $(HEADERS) tests/check.h | $(HBUILD)
	$(HOSTCC) $(CFLAGS) -o $@ tests/test_net_guard.c src/common/net_guard.c

$(QBUILD) $(HBUILD):
	mkdir -p $@

clean:
	rm -rf build

.PHONY: all test clean
