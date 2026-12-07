# gpu-soak — repeated GPU submissions to hunt the ring timeout. See
# src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/gpu-soak
#
# common/probe.c is linked for the shared output contract; the submission and
# scheduling logic is local to src/ (main.c for hardware, soak.c for the
# loop's schedule, config.c for the config file).

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := gpu-soak.elf
SRC := src/main.c src/config.c src/soak.c ../../common/probe.c ../../common/gpu.c ../../common/gpu-lifecycle.c
HDR := src/config.h src/soak.h ../../common/probe.h ../../common/gpu.h ../../common/gpu-lifecycle.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
