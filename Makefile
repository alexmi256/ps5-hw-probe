# ps5-hw-probe — top-level convenience targets.
#
# The container is the reference build environment (see docker/Dockerfile and
# docs/03-conventions.md). A native build with a host clang also works.

IMAGE  ?= ps5-hw-probe-build
DOCKER ?= docker
MOUNT  := -v "$(CURDIR):/work" -w /work

.PHONY: help docker-build docker-info docker-shell docker-sample

help: ## show this help
	@grep -hE '^[a-z-]+:.*?## ' $(MAKEFILE_LIST) \
		| awk -F':.*?## ' '{printf "  %-14s %s\n", $$1, $$2}'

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
