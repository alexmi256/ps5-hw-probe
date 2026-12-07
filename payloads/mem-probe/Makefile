# mem-probe - report the direct and flexible memory budgets before a soak.
# See src/main.c for what each line means and why it runs first.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/mem-probe

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := mem-probe.elf
SRC := src/main.c ../../common/probe.c
HDR := ../../common/probe.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
