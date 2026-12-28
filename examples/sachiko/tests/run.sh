#!/bin/sh
# No Twitch account, network access or real detector required.
set -u
gyr=$1
root=$2
. "$root/test/timeout.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/sachiko.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
trap 'exit 130' INT TERM
project="$root/examples/sachiko"
"$gyr" test --locked "$project/tests" || exit 1
"$gyr" build --locked "$project" -o "$tmp/sachiko" || exit 1
if [ "$(uname -s)" = Linux ] && [ "${GYR_TEST_KEYCHAIN:-}" != 1 ] &&
    ldd "$tmp/sachiko" 2>&1 | grep -q 'not found'; then
    echo "Sachiko native replay skipped (missing runtime libraries)"
    exit 0
fi
cat >"$tmp/expected" <<'OUT'
Maya !yt → YouTube: https://www.youtube.com/@itssolyanaa
Maya !uptime → demo has been live for 2h 5m
Maya !followage → Maya has been following demo for 1 year, 1 month, 23 days
Ash !deaths set 5 → demo has died 5 times this stream
Ash !deaths - → demo has died 4 times this stream
Ash !deaths → demo has died 4 times this stream
Ash !deaths+ → demo has died 5 times this stream
Ash !deaths → demo has died 5 times this stream
Ash !deaths → demo died 5 times last stream
Ash !lurk → Ash is now lurking. Enjoy the stream!
Sky just gifted 5 subs to the community! Thank you so much <3
OUT
bounded 30 "$tmp/sachiko" >"$tmp/out" || exit 1
diff -u "$tmp/expected" "$tmp/out" || exit 1
bounded 30 "$tmp/sachiko" --demo >"$tmp/out" || exit 1
diff -u "$tmp/expected" "$tmp/out" || exit 1
if bounded 10 "$tmp/sachiko" --invalid >"$tmp/invalid"; then exit 1; fi
grep -q 'Usage:' "$tmp/invalid" || exit 1
sh "$project/tests/detector.sh" "$tmp/sachiko" "$root" || exit 1
echo "Sachiko command replay passed"
