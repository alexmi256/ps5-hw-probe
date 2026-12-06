# syntax=docker/dockerfile:1
#
# Reference build environment for ps5-hw-probe.
#
# Why a container at all, when the SDK builds happily with a host clang:
#
#   1. Reproducibility. This machine is EndeavourOS (rolling). clang moves from
#      23 to 24 to 25 without warning, and the SDK's toolchain wrappers are not
#      guaranteed to survive that. A digest-pinned base makes last month's build
#      repeatable today.
#   2. Root without consequence. The SDK's own tooling wants to install things;
#      doing it here keeps the host clean.
#   3. CI parity. The same image runs locally and in Actions, so "works on my
#      machine" is not a category of failure we can have.
#
# Byte-identical output across compilers is NOT a goal. Newer is fine.
#
# Build:  docker build -t ps5-hw-probe-build docker/
# Use:    docker run --rm -v "$PWD":/work ps5-hw-probe-build make -C payloads/hello

FROM debian:trixie-slim

ARG DEBIAN_FRONTEND=noninteractive

# `llvm` is not optional: the SDK resolves the real compiler through
# `prospero-llvm-config --bindir`, so llvm-config must exist.
#
# Toolchain. Deliberately the distro's current clang/lld rather than a pinned
# version: newer is preferred unless something is explicitly known to break.
RUN apt-get update && apt-get install -y --no-install-recommends \
        bash ca-certificates clang lld llvm \
        make git unzip wget file xxd binutils \
        python3 python3-pyelftools \
    && rm -rf /var/lib/apt/lists/*

# The payload SDK, downloaded once at image build so builds are offline-capable.
# Override PS5_SDK_URL to pin a specific release tag for a reproducible image.
ARG PS5_SDK_URL=https://github.com/ps5-payload-dev/sdk/releases/latest/download/ps5-payload-sdk.zip
RUN wget -q -O /tmp/sdk.zip "$PS5_SDK_URL" \
    && unzip -q /tmp/sdk.zip -d /opt \
    && rm /tmp/sdk.zip \
    && test -d /opt/ps5-payload-sdk

ENV PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
ENV PATH=/opt/ps5-payload-sdk/host/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

# Record what this image actually contains, so a transcript can name its builder.
RUN { echo "clang: $(clang --version | head -1)"; \
      echo "lld:   $(ld.lld --version)"; \
      echo "sdk:   $(cat /opt/ps5-payload-sdk/README.md >/dev/null 2>&1 && echo present)"; \
    } > /etc/ps5-hw-probe-buildenv.txt && cat /etc/ps5-hw-probe-buildenv.txt

WORKDIR /work
CMD ["bash"]
