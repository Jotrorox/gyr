#!/bin/sh
# Foreground watcher for a Gyr project. Pass the application project and
# output directory, then any additional shader library directories to watch.
set -eu
project=${1:?usage: watch-shaders.sh PROJECT OUT [LIB ...]}
out=${2:?usage: watch-shaders.sh PROJECT OUT [LIB ...]}
shift 2
mkdir -p "$out"
gyr=${GYR:-gyr}
prev=
while :; do
	# Include names, contents, additions and removals, including atomic saves.
	now=$(find "$project" "$@" -name .gyr -prune -o -type f \( -name '*.gyr' -o -name gyr.toml \) -exec cksum {} + | LC_ALL=C sort | cksum)
	if [ "$now" != "$prev" ]; then
		prev=$now
		if [ -n "${GYR_SHADER_ENGINE:-}" ]; then
			"$gyr" check --host native --shader-engine "$GYR_SHADER_ENGINE" --emit-shaders "$out" "$project" || :
		else
			"$gyr" check --host native --emit-shaders "$out" "$project" || :
		fi
	fi
	sleep 1
done
