#!/bin/bash
# Run the OpenTTD built by build.sh, displayed through WSLg (no sound).
# Settings and saves are kept in build/home. Arguments are passed to openttd.
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${OPENTTD_IMAGE:-openttd-jgrpp-dev}"

mkdir -p "$src/build/home"

# Windows fonts, so that Japanese text can be displayed.
fonts=()
win_fonts="${WINDOWS_FONTS:-/mnt/c/Windows/Fonts}"
[ -d "$win_fonts" ] && fonts=(-v "$win_fonts:/usr/share/fonts/windows:ro")

# Start in Japanese unless a language has already been chosen. The game does not
# pick it from LANG, because the translation is not complete enough.
cfg="$src/build/home/.config/openttd/openttd.cfg"
if [ ! -e "$cfg" ]; then
	mkdir -p "$(dirname "$cfg")"
	printf '[misc]\nlanguage = "japanese.lng"\n' > "$cfg"
fi

exec docker run --rm --init -u "$(id -u):$(id -g)" -e HOME=/src/build/home \
	-e DISPLAY="${DISPLAY:-:0}" -e LANG=ja_JP.UTF-8 "${fonts[@]}" \
	-v /tmp/.X11-unix:/tmp/.X11-unix -v /mnt/wslg:/mnt/wslg \
	-v "$src:/src" -w /src/build "$image" \
	bash -c 'd="$HOME/.local/share/openttd/baseset"; mkdir -p "$d"
		cp -r /usr/share/games/openttd/baseset/. "$d/"
		exec ./openttd "$@"' openttd "$@"
