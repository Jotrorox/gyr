#!/bin/sh
# Rebuild the local Keychain clients with stable, distinct signing identities.
set -eu

die() {
    echo "twitch-macos: $*" >&2
    exit 1
}

usage='usage: sh tools/twitch-macos.sh [twitch_login|twitch_framework|sachiko|all]'
[ "$#" -le 1 ] || die "$usage"
case ${1-twitch_login} in
    twitch_login|twitch_framework|sachiko) targets=${1-twitch_login} ;;
    all) targets='twitch_login twitch_framework sachiko' ;;
    -h|--help) echo "$usage"; exit 0 ;;
    *) die "$usage" ;;
esac

[ "$(uname -s)" = Darwin ] || die "macOS is required"
root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
gyr=${GYR:-"$root/build/gyr"}
[ -x "$gyr" ] || die "build Gyr first or set GYR to the compiler path"

# Select only a valid Apple Development identity, even with an explicit
# fingerprint. Never fall back to a distribution or ad hoc signature.
identities=$(security find-identity -v -p codesigning)
identity=$(printf '%s\n' "$identities" | awk '
    /^[[:space:]]*[0-9]+\) / && /"Apple Development:/ && length($2) == 40 && $2 ~ /^[[:xdigit:]]+$/ {
        wanted = toupper(ENVIRON["TWITCH_SIGN_IDENTITY"])
        if (wanted == "" || wanted == toupper($2)) print $2
    }' | sort -u)
[ -n "$identity" ] || die "no matching Apple Development signing identity"
[ "${#identity}" -eq 40 ] || die "multiple Apple Development identities, set TWITCH_SIGN_IDENTITY to one full SHA-1 fingerprint"

mkdir -p "$root/build"
stage=$(mktemp -d "$root/build/.twitch-macos.XXXXXX")
trap 'rm -rf "$stage"' EXIT
trap 'exit 130' INT TERM HUP
for target in $targets; do
    [ ! -d "$root/build/$target" ] || die "build/$target is a directory"
    binary=$stage/$target
    "$gyr" build --locked --release "$root/examples/$target" -o "$binary"
    codesign --force --timestamp=none --options runtime \
        --identifier "org.gyr.twitch.$target" --sign "$identity" "$binary"
    codesign --verify --strict "$binary"
done

# Preserve the previous working tools if any build or signature check fails.
for target in $targets; do
    mv -f "$stage/$target" "$root/build/$target"
    echo "Signed build/$target for local use."
done
