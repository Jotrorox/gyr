#!/bin/sh
# Exercise real TCP/TLS and cooperative I/O without an external network.
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-irc.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
ext=
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ext=.exe ;; esac

for test in loopback runner/runner; do
    bounded 180 "$gyr" build --locked --host native "$root/test/irc/$test.gyr" -o "$tmp/${test##*/}$ext" || exit 1
    bounded 20 "$tmp/${test##*/}$ext" || exit 1
    echo "ok    irc $test"
done

for name in irc_bot irc_notify; do
    bounded 180 "$gyr" build --locked "$root/examples/$name" -o "$tmp/$name$ext" || exit 1
    bounded 10 "$tmp/$name$ext" >"$tmp/out" 2>&1
    if [ "$?" != 2 ] || ! grep -q "Usage: $name" "$tmp/out"; then
        cat "$tmp/out"
        echo "FAIL  irc: $name with no arguments" >&2
        exit 1
    fi
    echo "ok    irc $name"
done

bounded 20 "$tmp/irc_bot$ext" --headless || exit 1
echo "ok    irc bot mock"

# Overlay the chat model and workers with a test-only entry point. The
# certificates, lock file and built executable all stay in the temp tree.
chat=$tmp/chat
mkdir -p "$chat/src" || exit 2
# Keep main's helpers too, since the connection and workspace models
# share UI callbacks. Replace just the native entry point.
cp "$root/examples/irc_chat/src/"*.gyr "$chat/src/" || exit 2
sed '/^async fn main()/,$d' "$root/examples/irc_chat/src/main.gyr" >"$chat/src/window.gyr" || exit 2
cp "$root/test/irc/chat/gyr.toml" "$chat/" || exit 2
cp "$root/test/irc/chat/main.gyr.in" "$chat/src/main.gyr" || exit 2
cp "$root/test/tls/certs/p256.der" "$root/test/tls/certs/p256.key.der" "$chat/" || exit 2
bounded 180 env GYR_LIB="$root/lib" "$gyr" build "$chat" -o "$tmp/irc_chat$ext" || exit 1
bounded 20 "$tmp/irc_chat$ext" || exit 1
echo "ok    irc chat workers"
