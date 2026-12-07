# vram-frame-soak — the vram-pattern compute dispatch inside a VideoOut frame
# loop. See src/main.c for why this exists.
#
# Build inside the reference container:
#   make docker-shell
#   make -C payloads/vram-frame-soak
#
# The compute shader is vram-pattern's, and is assembled at build time from
# ../vram-pattern/src/compute_fill.s with llvm-mc-18 / llvm-objcopy-18, exactly
# as BrinooTk/castation's tools/build-gpu-probe.sh does, then embedded with
# .incbin. Both tools are part of the container's llvm-18 package
# (docker/Dockerfile). `make check` is host-only and never invokes them.
#
# Links common/probe.c for the verdict, common/gpu*.c for the AGC lifecycle and
# libSceVideoOut for the frame loop. src/config.c and src/frame.c are the
# host-testable core; tests/host compiles them a second time.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

LLVM_MC      ?= llvm-mc-18
LLVM_OBJCOPY ?= llvm-objcopy-18

ifeq ($(strip $(PS5_PAYLOAD_SDK)),)
    $(error PS5_PAYLOAD_SDK is undefined; use `make docker-shell` from the repo root)
endif

include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

ELF := vram-frame-soak.elf
SHADER     := ../vram-pattern/src/compute_fill.s
SHADER_OBJ := build/compute_fill.o
SHADER_BIN := build/compute_fill.bin
SRC := src/main.c src/config.c src/frame.c ../vram-pattern/src/vram.c \
       ../../common/probe.c ../../common/patterns.c ../../common/gpu.c \
       ../../common/gpu-lifecycle.c
HDR := src/config.h src/frame.h ../vram-pattern/src/vram.h \
       ../../common/probe.h ../../common/patterns.h ../../common/gpu.h \
       ../../common/gpu-lifecycle.h

CFLAGS := -Wall -Wextra -Werror -O2

all: $(ELF)

# gfx1030, wave64 only: the shader indexes one word per 64-thread group and the
# command stream sets RSRC1 to match. Same triple/mcpu/mattr as castation.
$(SHADER_OBJ): $(SHADER)
	@mkdir -p build
	$(LLVM_MC) -triple=amdgcn-amd-amdhsa -mcpu=gfx1030 \
		-mattr=+wavefrontsize64,-wavefrontsize32 -filetype=obj $< -o $@
	@echo "shader: assembled $(SHADER) -> $(SHADER_OBJ)"

$(SHADER_BIN): $(SHADER_OBJ)
	$(LLVM_OBJCOPY) --dump-section .text=$@ $<
	@echo "shader: dumped .text -> $(SHADER_BIN) ($$(wc -c < $@) bytes)"

$(ELF): $(SRC) $(HDR) $(SHADER_BIN)
	$(CC) $(CFLAGS) -o $@ $(SRC) -lSceVideoOut

clean:
	rm -f $(ELF)
	rm -rf build

.PHONY: all clean
