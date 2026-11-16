# latewatch build. Run from a shell where the QNX SDP 8.0 environment is
# loaded (qnxsdp-env.sh on Linux, qnxsdp-env.bat on Windows).
#
#   make            build for both targets
#   make ARCH=aarch64le   Raspberry Pi 5 only
#   make ARCH=x86_64      QEMU x86_64 only
#   make clean

ARCHES ?= aarch64le x86_64
ARCH ?=
CFLAGS := -std=c11 -D_QNX_SOURCE -O2 -Wall -Wextra -Werror -Wconversion -Wshadow -Iinclude

CORE   := src/core/lw_core.c
CLIENT := src/client/lw_client.c
SERVER := src/server/latewatchd.c src/server/status.c
DEMO   := src/demo/lw_demo.c
ROGUE  := src/demo/lw_rogue.c
BBOX   := src/blackbox/lw_blackbox.c
TESTS  := tests/unit/test_core.c
HDRS   := $(wildcard include/*.h include/latewatch/*.h src/server/*.h)

ifeq ($(ARCH),)
all:
	$(foreach a,$(ARCHES),$(MAKE) ARCH=$(a) &&) echo built: $(ARCHES)
else
CC  := qcc -Vgcc_nto$(ARCH)
OUT := build/$(ARCH)

all: $(OUT)/latewatchd $(OUT)/lw_demo $(OUT)/lw_rogue $(OUT)/lw_blackbox $(OUT)/lw_top $(OUT)/test_core

$(OUT)/lw_top: src/demo/lw_top.c | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/demo/lw_top.c

$(OUT)/lw_blackbox: $(BBOX) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(BBOX) -ltracelog -Wl,-Bstatic -ltraceparser -Wl,-Bdynamic

$(OUT):
	mkdir -p $(OUT)

$(OUT)/latewatchd: $(SERVER) $(CORE) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SERVER) $(CORE) -lsecpol

$(OUT)/lw_demo: $(DEMO) $(CLIENT) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(DEMO) $(CLIENT)

$(OUT)/lw_rogue: $(ROGUE) $(CLIENT) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(ROGUE) $(CLIENT)

$(OUT)/test_core: $(TESTS) $(CORE) $(HDRS) | $(OUT)
	$(CC) $(CFLAGS) -o $@ $(TESTS) $(CORE)
endif

clean:
	rm -rf build

.PHONY: all clean
