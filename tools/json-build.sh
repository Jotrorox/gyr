#!/bin/sh
# Regenerate the project-local comptime input before each gyr build.
set -eu
if [ "$#" -lt 2 ]; then
	echo "usage: gyr-json-build FILE_OR_DIR PROJECT_DIR [gyr build options...]" >&2
	exit 2
fi
data=$1
project=$2
shift 2
if [ ! -f "$project/gyr.toml" ]; then
	echo "gyr-json-build: no $project/gyr.toml" >&2
	exit 1
fi
bin=$(cd "$(dirname "$0")" && pwd)
if [ ! -x "$bin/gyr-json-pack" ]; then
	bin=${OUT:-"$bin/../build"}
fi
mkdir -p "$project/.gyr"
"$bin/gyr-json-pack" "$data" "$project/.gyr/data.jpack"
exec "$bin/gyr" build "$project" "$@"
