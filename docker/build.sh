#!/bin/bash
# Build the image if needed, then configure and compile OpenTTD in a container.
# Output goes to build/ in the source tree. Arguments are passed to ninja; without
# any, only the game is built. Use "all" to also build the tests.
#
# Compiled objects are cached outside the source tree, so that another branch or
# worktree can reuse them. -g1 keeps function names and line numbers, but not local
# variables; for a debugger, run with OPENTTD_DEBUG_INFO=-g.
#
# Compiler warnings are hidden (-w), errors are not. Show them with OPENTTD_WARNINGS=1.
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${OPENTTD_IMAGE:-openttd-jgrpp-dev}"

docker build -t "$image" "$src/docker"
cache="${OPENTTD_CCACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/openttd-ccache}"
flags="-O2 ${OPENTTD_DEBUG_INFO:--g1} -DNDEBUG"
[ -n "${OPENTTD_WARNINGS:-}" ] || flags="$flags -w"
[ $# -gt 0 ] || set -- openttd
mkdir -p "$src/build/home" "$cache"

# Two builds at once would write to the same files, so wait for the other one.
exec 9> "$src/build/.docker-build.lock"
flock -n 9 || { echo "Another build is running, waiting for it to finish..."; flock 9; }

exec docker run --rm --init -u "$(id -u):$(id -g)" -e HOME=/src/build/home \
	-e CCACHE_DIR=/ccache -e FLAGS="$flags" -v "$cache:/ccache" -v "$src:/src" "$image" \
	bash -c 'cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo \
			-DCMAKE_C_FLAGS_RELWITHDEBINFO="$FLAGS" -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="$FLAGS" \
			-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
			-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=mold &&
		exec ninja -C build "$@"' build "$@"
