#!/bin/bash
# Let the bundled NewFeatureAI companies play against each other without a window,
# in the OpenTTD built by build.sh. Arguments are passed to utils/ai_test/run.py,
# or to another script of that folder: AI_TEST=plan.py docker/ai_test.sh
set -euo pipefail
src="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${OPENTTD_IMAGE:-openttd-jgrpp-dev}"

mkdir -p "$src/build/home"
exec docker run --rm --init -u "$(id -u):$(id -g)" -e HOME=/src/build/home -e AI_TEST="${AI_TEST:-run.py}" \
	-v "$src:/src" -w /src "$image" \
	bash -c 'd="$HOME/.local/share/openttd/baseset"; mkdir -p "$d"
		cp -r /usr/share/games/openttd/baseset/. "$d/"
		exec python3 "utils/ai_test/$AI_TEST" "$@"' ai_test "$@"
