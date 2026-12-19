#!/bin/sh
# Check complete unmodified Lua 5.5.1 scripts independently of the
# vendored excerpts. Use upstream's portable, short settings. Report
# every mismatch in one pass, including changes to known stop points.
set -eu
if [ "$#" -ne 3 ]; then
    echo "usage: $0 path/to/gyr-lua path/to/lua path/to/lua-5.5.1-tests" >&2
    exit 2
fi
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"
absolute() {
    case $1 in /* | [A-Za-z]:/*) printf '%s\n' "$1" ;; *) printf '%s/%s\n' "$PWD" "$1" ;; esac
}
gyr_lua=$(absolute "$1")
ref=$(absolute "$2")
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-compare.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
unset LUA_PATH LUA_PATH_5_5 LUA_INIT LUA_INIT_5_5
cd "$3"
"$ref" -E -e 'assert(_VERSION=="Lua 5.5")'
# The suite uses T for private C tests. A regular Lua executable omits T.
setup='_U=true; _soft=true; _port=true; _nomsg=true; function Message() end'
failed=0
for script in calls constructs coroutine db errors events gc gengc goto literals locals math nextvar sort strings; do
    code="$setup; dofile('$script.lua')"
    if ! bounded 90 "$ref" -E -e "$code" >"$tmp/ref" 2>&1; then
        echo "FAIL  reference $script.lua"
        tail -10 "$tmp/ref"
        failed=1
        continue
    fi
    # Each of these files calls string.dump unconditionally.
    case $script in
        calls) line=361 ;;
        db) line=55 ;;
        errors) line=307 ;;
        *) line= ;;
    esac
    if bounded 90 "$gyr_lua" -e "$code" >"$tmp/out" 2>"$tmp/err"; then
        echo "ok    $script.lua"
    elif [ -n "$line" ] && grep -q "^lua:$line: attempt to call a nil value" "$tmp/err" &&
        sed -n "${line}p" "$script.lua" | grep -q 'string[.]dump'; then
        echo "gap   $script.lua:$line requires string.dump"
    else
        echo "FAIL  $script.lua"
        tail -10 "$tmp/out"
        cat "$tmp/err"
        failed=1
    fi
done
exit "$failed"
