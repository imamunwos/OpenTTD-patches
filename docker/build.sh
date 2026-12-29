#!/bin/bash
# Build the image if needed, then configure and compile OpenTTD in a container.
# Output goes to build/ in the source tree. Extra arguments are passed to ninja.
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${OPENTTD_IMAGE:-openttd-jgrpp-dev}"

docker build -t "$image" "$src/docker"
mkdir -p "$src/build/home"
exec docker run --rm --init -u "$(id -u):$(id -g)" -e HOME=/src/build/home \
	-v "$src:/src" "$image" \
	bash -c 'cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && exec ninja -C build "$@"' build "$@"
