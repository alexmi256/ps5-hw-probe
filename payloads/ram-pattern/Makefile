# ram-pattern — see src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/ram-pattern

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := ram-pattern.elf
SRC := src/main.c src/config.c ../../common/probe.c ../../common/patterns.c
HDR := src/config.h ../../common/probe.h ../../common/patterns.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
