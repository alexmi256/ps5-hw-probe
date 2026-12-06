PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := hello-log.elf
SRC := src/main.c ../../common/probe.c
HDR := ../../common/probe.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
