#!/bin/bash
# Run the OpenTTD built by build.sh, displayed through WSLg (no sound).
# Settings and saves are kept in build/home. Arguments are passed to openttd.
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${OPENTTD_IMAGE:-openttd-jgrpp-dev}"

mkdir -p "$src/build/home"
exec docker run --rm --init -u "$(id -u):$(id -g)" -e HOME=/src/build/home \
	-e DISPLAY="${DISPLAY:-:0}" \
	-v /tmp/.X11-unix:/tmp/.X11-unix -v /mnt/wslg:/mnt/wslg \
	-v "$src:/src" -w /src/build "$image" \
	bash -c 'd="$HOME/.local/share/openttd/baseset"; mkdir -p "$d"
		cp -r /usr/share/games/openttd/baseset/. "$d/"
		exec ./openttd "$@"' openttd "$@"
