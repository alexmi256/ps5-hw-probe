# ram-soak — sustained + random-access memory stress with rolling verification.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/ram-soak

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := ram-soak.elf
SRC := src/main.c src/config.c src/soak.c ../../common/probe.c ../../common/patterns.c ../../common/coverage.c
HDR := src/config.h src/soak.h ../../common/probe.h ../../common/patterns.h ../../common/coverage.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

$(ELF): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -f $(ELF)

.PHONY: all clean
