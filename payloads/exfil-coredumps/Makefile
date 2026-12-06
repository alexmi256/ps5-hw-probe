# exfil-coredumps — see src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/exfil-coredumps

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := exfil-coredumps.elf
SRC := src/main.c

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC)
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f $(ELF)

.PHONY: all clean
