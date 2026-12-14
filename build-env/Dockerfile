# Build environment for PS5 payloads (ps5-payload-sdk) — used for upstream ps5-discord-ng
# and for ps5-twitch-live.
# clang-20: with clang-18 upstream discord_cave grows to 7199 B and trips its 6144 B _Static_assert.
FROM ubuntu:24.04

ARG SDK_VERSION=v0.50
ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        bash ca-certificates wget unzip git make cmake ninja-build meson pkg-config \
        clang-20 lld-20 llvm-20 binutils python3 python3-pyelftools file \
        gcc libc6-dev ffmpeg libssl-dev openssl \
    && rm -rf /var/lib/apt/lists/* \
    && ln -sf /usr/bin/ld.lld-20 /usr/local/bin/ld.lld \
    && ln -sf /usr/bin/llvm-objcopy-20 /usr/local/bin/llvm-objcopy \
    && ln -sf /usr/bin/llvm-nm-20 /usr/local/bin/llvm-nm \
    && ln -sf /usr/bin/clang-20 /usr/local/bin/clang \
    && ln -sf /usr/bin/llvm-config-20 /usr/local/bin/llvm-config

RUN wget -q "https://github.com/ps5-payload-dev/sdk/releases/download/${SDK_VERSION}/ps5-payload-sdk.zip" -O /tmp/sdk.zip \
    && unzip -q /tmp/sdk.zip -d /opt \
    && rm /tmp/sdk.zip \
    && test -x /opt/ps5-payload-sdk/bin/prospero-clang

ENV PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk \
    LLVM_CONFIG=/usr/bin/llvm-config-20 \
    PATH=/opt/ps5-payload-sdk/bin:$PATH

WORKDIR /work
