# ps5-hw-probe — top-level convenience targets.
#
# The container is the reference build environment (see docker/Dockerfile and
# docs/03-conventions.md). A native build with a host clang also works.

IMAGE  ?= ps5-hw-probe-build
DOCKER ?= docker
MOUNT  := -v "$(CURDIR):/work" -w /work

.PHONY: help check docker-build docker-info docker-shell docker-sample

help: ## show this help
	@grep -hE '^[a-z-]+:.*?## ' $(MAKEFILE_LIST) \
		| awk -F':.*?## ' '{printf "  %-14s %s\n", $$1, $$2}'

# Host tests: no SDK, no console, no container. This is the CI signal.
HOST_CC     ?= cc
HOST_CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror

check: out/test_patterns out/test_probe out/test_ram_pattern out/test_ram_soak out/test_gpu_smoke out/test_gpu_soak out/test_vram_pattern out/test_vram_frame_soak out/test_gpu out/test_watchdog ## run host unit tests (no SDK, no console)
	@./out/test_patterns
	@./out/test_probe
	@./out/test_ram_pattern
	@./out/test_ram_soak
	@./out/test_gpu_smoke
	@./out/test_gpu_soak
	@./out/test_vram_pattern
	@./out/test_vram_frame_soak
	@./out/test_gpu
	@./out/test_watchdog
	@bash tests/host/test_tools.sh
	@bash tests/host/test_emc_report.sh

out/test_patterns: tests/host/test_patterns.c common/patterns.c common/patterns.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_patterns.c common/patterns.c

out/test_probe: tests/host/test_probe.c common/probe.c common/probe.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_probe.c common/probe.c

out/test_ram_pattern: tests/host/test_ram_pattern.c payloads/ram-pattern/src/config.c payloads/ram-pattern/src/config.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_ram_pattern.c payloads/ram-pattern/src/config.c

out/test_ram_soak: tests/host/test_ram_soak.c payloads/ram-soak/src/soak.c payloads/ram-soak/src/soak.h payloads/ram-soak/src/config.c payloads/ram-soak/src/config.h common/patterns.c common/patterns.h common/coverage.c common/coverage.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_ram_soak.c payloads/ram-soak/src/soak.c payloads/ram-soak/src/config.c common/patterns.c common/coverage.c

out/test_gpu_smoke: tests/host/test_gpu_smoke.c payloads/gpu-smoke/src/config.c payloads/gpu-smoke/src/config.h common/gpu-strategy.c common/gpu-strategy.h common/gpu.h common/probe.c common/probe.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_gpu_smoke.c payloads/gpu-smoke/src/config.c common/gpu-strategy.c common/probe.c -ldl

out/test_vram_pattern: tests/host/test_vram_pattern.c payloads/vram-pattern/src/vram.c payloads/vram-pattern/src/vram.h payloads/vram-pattern/src/soak.c payloads/vram-pattern/src/soak.h payloads/vram-pattern/src/config.c payloads/vram-pattern/src/config.h common/patterns.c common/patterns.h common/coverage.c common/coverage.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_vram_pattern.c payloads/vram-pattern/src/vram.c payloads/vram-pattern/src/soak.c payloads/vram-pattern/src/config.c common/patterns.c common/coverage.c

out/test_vram_frame_soak: tests/host/test_vram_frame_soak.c payloads/vram-frame-soak/src/config.c payloads/vram-frame-soak/src/config.h payloads/vram-frame-soak/src/frame.c payloads/vram-frame-soak/src/frame.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_vram_frame_soak.c payloads/vram-frame-soak/src/config.c payloads/vram-frame-soak/src/frame.c

out/test_gpu_soak: tests/host/test_gpu_soak.c payloads/gpu-soak/src/config.c payloads/gpu-soak/src/config.h payloads/gpu-soak/src/soak.c payloads/gpu-soak/src/soak.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_gpu_soak.c payloads/gpu-soak/src/config.c payloads/gpu-soak/src/soak.c

out/test_gpu: tests/host/test_gpu.c common/gpu.c common/gpu.h common/gpu-strategy.c common/gpu-strategy.h common/probe.c common/probe.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_gpu.c common/gpu.c common/gpu-strategy.c common/probe.c -ldl

out/test_watchdog: tests/host/test_watchdog.c common/gpu-lifecycle.c common/gpu-lifecycle.h common/gpu.c common/gpu.h common/probe.c common/probe.h
	@mkdir -p out
	$(HOST_CC) $(HOST_CFLAGS) -o $@ tests/host/test_watchdog.c common/gpu-lifecycle.c common/gpu.c common/probe.c -ldl

docker-build: ## build the reference build image
	$(DOCKER) build -t $(IMAGE) docker/

docker-info: ## print the compilers and SDK inside the image
	$(DOCKER) run --rm $(IMAGE) cat /etc/ps5-hw-probe-buildenv.txt

docker-shell: ## interactive shell in the image with the repo mounted
	$(DOCKER) run --rm -it $(MOUNT) $(IMAGE) bash

docker-sample: ## build the upstream hello_world sample and copy it to ./out
	@mkdir -p out
	$(DOCKER) run --rm $(MOUNT) $(IMAGE) \
		sh -c 'make -C $$PS5_PAYLOAD_SDK/samples/hello_world >/dev/null && \
		       cp $$PS5_PAYLOAD_SDK/samples/hello_world/hello_world.elf /work/out/ && \
		       readelf -h /work/out/hello_world.elf | grep -E "OS/ABI|Entry"'
