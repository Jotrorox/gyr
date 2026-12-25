#!/bin/sh
# Native display and GPU required. Run from the repository root.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/../.." && pwd)
cd "$root"
. "$root/test/timeout.sh"
gyr=${1:-"$root/build/gyr"}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/lib" "$work/examples" "$work/data"
"$gyr" build examples/workspace -o "$work/demo"
# Emit a compatible shader with a different body, leaving the actual
# application and its sources untouched.
for package in lib/gfx lib/gui lib/game examples/workspace; do
    mkdir -p "$work/$package"
    cp -R "$package/gyr.toml" "$package/src" "$work/$package/"
done
ln -s "$root/lib/img" "$work/lib/img"
src="$work/lib/gfx/src/gfx.gyr"
sed 's/grow = (1.0 + q.params.w/grow = (1.1 + q.params.w/' "$src" >"$work/edit"
mv "$work/edit" "$src"
"$gyr" check --emit-shaders "$work/data" "$work/examples/workspace"
printf '%s' '{"gap":5}' >"$work/data/theme.json"
printf '%s' 'Original' >"$work/data/guide.md"
"$work/demo" --live-smoke "$work/data" >"$work/log" 2>&1 &
peer=$!
i=0
while ! grep -q '^workspace live ready' "$work/log"; do
    if [ "$i" -ge 100 ] || ! kill -0 "$peer" 2>/dev/null; then
        reap "$peer" 1 || :
        cat "$work/log"
        exit 1
    fi
    sleep 0.1
    i=$((i + 1))
done
printf '%s' '{"gap":9}' >"$work/data/new"
mv "$work/data/new" "$work/data/theme.json"
printf '%s' 'Revised' >"$work/data/guide.md"
reap "$peer" 15 || { cat "$work/log"; exit 1; }
grep '^workspace live passed' "$work/log"
