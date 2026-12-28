#!/bin/sh
# Test local rebuilds with a fake compiler and signing tools on every host.
set -eu
root=$1
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-twitch-sign.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
mkdir -p "$tmp/tools" "$tmp/build" "$tmp/bin"
cp "$root/tools/twitch-macos.sh" "$tmp/tools/"
cd "$tmp"
unset TWITCH_SIGN_IDENTITY GYR FAIL_VERIFY
export PATH="$tmp/bin:$PATH"
dev=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA
other=BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB
dist=CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC
printf '  1) %s "Apple Distribution: Test"\n' "$dist" >identities
cat >bin/uname <<'EOF'
#!/bin/sh
echo Darwin
EOF
cat >bin/security <<'EOF'
#!/bin/sh
[ "$*" = "find-identity -v -p codesigning" ] && cat identities
EOF
cat >build/gyr <<'EOF'
#!/bin/sh
set -eu
[ "$1 $2 $3 $5" = "build --locked --release -o" ]
basename "$4" >"$6"
EOF
cat >bin/codesign <<'EOF'
#!/bin/sh
set -eu
if [ "$1" = --verify ]; then
    [ "$2" = --strict ]
    [ "${3##*/}" != "${FAIL_VERIFY:-}" ]
    echo verified >>"$3"
else
    [ "$1 $2 $3 $4 $5 $7" = "--force --timestamp=none --options runtime --identifier --sign" ]
    printf '%s %s\n' "$6" "$8" >>"$9"
fi
EOF
chmod +x bin/* build/gyr

reject() {
    if sh tools/twitch-macos.sh "$@" >log 2>&1; then
        echo "Unexpected success for twitch-macos.sh $*" >&2
        exit 1
    fi
}

reject all
printf '  2) %s "Apple Development: Test"\n' "$dev" >>identities
reject ../unrelated
(export TWITCH_SIGN_IDENTITY=$dist; reject all)
sh tools/twitch-macos.sh >/dev/null
cp build/twitch_login original
printf '  3) %s "Apple Development: Other"\n' "$other" >>identities
reject all
(export TWITCH_SIGN_IDENTITY=$other FAIL_VERIFY=sachiko; reject all)
cmp original build/twitch_login
[ ! -e build/twitch_framework ]
TWITCH_SIGN_IDENTITY=$dev sh tools/twitch-macos.sh all >/dev/null
cmp original build/twitch_login
for target in twitch_login twitch_framework sachiko; do
    printf '%s\norg.gyr.twitch.%s %s\nverified\n' "$target" "$target" "$dev" >expected
    diff -u expected "build/$target"
done
echo "Twitch local signing and rebuild checks passed"
