FROM debian:trixie-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build ccache mold pkg-config ca-certificates \
        libsdl2-dev liblzo2-dev libzstd-dev liblzma-dev zlib1g-dev libpng-dev \
        libfreetype-dev libfontconfig-dev libharfbuzz-dev libicu-dev libcurl4-openssl-dev \
        openttd-opengfx python3 fonts-droid-fallback fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
