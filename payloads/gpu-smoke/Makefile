# gpu-smoke — first GPU submission test. See src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/gpu-smoke
#
# common/patterns.c is linked for the shared contract even though this payload
# verifies a single 64-bit readback rather than a patterns.c sweep; keeping the
# same link line as the other payloads is deliberate (vram-pattern will reuse
# it).

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := gpu-smoke.elf
SRC := src/main.c src/config.c ../../common/probe.c ../../common/patterns.c ../../common/gpu.c ../../common/gpu-strategy.c ../../common/gpu-lifecycle.c
HDR := src/config.h ../../common/probe.h ../../common/patterns.h ../../common/gpu.h ../../common/gpu-strategy.h ../../common/gpu-lifecycle.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
