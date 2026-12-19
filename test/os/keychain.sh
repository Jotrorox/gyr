#!/bin/sh
# Exercise every native link, including on CI machines without a user
# credential store. Only the opt-in live test needs an unlocked session.
set -eu
gyr=$1
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-keychain.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
. "$root/test/timeout.sh"
for target in linux-aarch64 linux-x86_64 macos-aarch64 windows-x86_64; do
    "$gyr" build --host "$target" "$root/test/os/keychain.gyr" -o "$tmp/$target"
done
"$gyr" build --host native "$root/test/os/keychain.gyr" -o "$tmp/keychain"
if [ "$(uname -s)" = Linux ] && [ "${GYR_TEST_KEYCHAIN:-}" != 1 ] &&
    ldd "$tmp/keychain" 2>&1 | grep -q 'not found'; then
    echo "keychain: native test skipped (missing runtime libraries)"
    exit 0
fi
bounded 60 "$tmp/keychain" || exit $?
