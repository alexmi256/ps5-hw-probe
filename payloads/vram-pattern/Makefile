# vram-pattern — GPU-side GDDR6 pattern test. See src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/vram-pattern
#
# Links common/patterns.c for the CPU fill and common/probe.c for the verdict,
# matching the other payloads. src/vram.c holds the marker-selection and
# stray-write classification, which tests/host compiles a second time.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := vram-pattern.elf
SRC := src/main.c src/config.c src/vram.c ../../common/probe.c ../../common/patterns.c ../../common/gpu.c ../../common/gpu-lifecycle.c
HDR := src/config.h src/vram.h ../../common/probe.h ../../common/patterns.h ../../common/gpu.h ../../common/gpu-lifecycle.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
