#!/bin/sh
# Exercise real TLS/WebSocket framing and the offline example programs.
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"

# Sanitizer builds verify the compiler IR for each example.
compile_secs=240
if [ "${DEBUG:-0}" = 1 ]; then compile_secs=600; fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-twitch.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
unset TWITCH_CLIENT_ID TWITCH_CLIENT_SECRET TWITCH_TOKEN TWITCH_ACCESS_TOKEN
unset TWITCH_BOT_USERNAME TWITCH_CHANNELS TWITCH_REFRESH_TOKEN TWITCH_SCOPES TWITCH_PREFIX BOT_PREFIX

bounded 15 sh "$root/test/twitch/signing.sh" "$root" || exit 1
bounded "$compile_secs" "$gyr" doc --test "$root/lib/twitch" || exit 1
bounded "$compile_secs" "$gyr" build --locked "$root/lib/twitch/integration" -o "$tmp/session" || exit 1
bounded 30 "$tmp/session" || exit 1
bounded "$compile_secs" "$gyr" build --locked "$root/examples/twitch_bot" -o "$tmp/bot" || exit 1
for n in 1 2; do
    bounded 10 "$tmp/bot" --demo "$tmp/score" >"$tmp/out" || exit 1
    printf '@alice Pong!\n@mod Wins: %s\n@alice Wins: %s\n' "$n" "$n" >"$tmp/expected"
    diff -u "$tmp/expected" "$tmp/out" || exit 1
    [ "$(cat "$tmp/score")" = "$n" ] || exit 1
done
printf 'invalid\n' >"$tmp/score"
if bounded 10 "$tmp/bot" --demo "$tmp/score" >"$tmp/out"; then exit 1; fi
[ "$(cat "$tmp/score")" = invalid ] || exit 1
grep -q Invalid "$tmp/out" || exit 1
echo "Twitch bot commands and persistence passed"

bounded "$compile_secs" "$gyr" build --locked "$root/examples/twitch_overlay" -o "$tmp/overlay" || exit 1
bounded 15 "$tmp/overlay" --headless || exit 1

bounded "$compile_secs" "$gyr" build --locked "$root/examples/twitch_framework" -o "$tmp/framework" || exit 1
bounded "$compile_secs" "$gyr" build --locked "$root/examples/twitch_login" -o "$tmp/login" || exit 1
if [ "$(uname -s)" = Linux ] && ldd "$tmp/login" 2>&1 | grep -q 'not found'; then
    echo "Twitch login and framework binaries compiled, skipping native credential loader (missing runtime libraries)"
    exit 0
fi
bounded 10 "$tmp/login" --help >"$tmp/out" || exit 1
grep -q twitch_login "$tmp/out" || exit 1
if bounded 10 "$tmp/login" validate --env "$tmp/missing" >"$tmp/out"; then exit 1; fi
grep -q TWITCH_CLIENT_ID "$tmp/out" || exit 1
printf 'Pong!\n!ping, !help\nWelcome, raiders!\n' >"$tmp/expected"
bounded 10 "$tmp/framework" >"$tmp/out" || exit 1
diff -u "$tmp/expected" "$tmp/out" || exit 1
bounded 10 "$tmp/framework" --demo >"$tmp/out" || exit 1
diff -u "$tmp/expected" "$tmp/out" || exit 1
echo "Twitch framework and login CLI passed"
