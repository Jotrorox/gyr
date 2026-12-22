#!/bin/sh
# Build the pure Gyr CLI and run each upstream script in a fresh VM.
set -eu
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
case $root in /* | [A-Za-z]:/*) ;; *) root=$(pwd)/$root ;; esac
unset LUA_PATH LUA_PATH_5_5
if [ -n "${LUA_REFERENCE:-}" ]; then
    case $LUA_REFERENCE in /* | [A-Za-z]:/*) ;; */*) LUA_REFERENCE=$(pwd)/$LUA_REFERENCE ;; esac
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-lua.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
(cd "$root/examples/lua_cli" && "$gyr" check --locked)
"$gyr" build "$root/examples/lua_cli" -o "$tmp/lua"
. "$root/test/timeout.sh"
export TMPDIR="$tmp"

# The embedding API, from an async program.
echo "lua: async embedding"
"$gyr" build "$root/test/lua/async" -o "$tmp/async"
bounded 20 "$tmp/async" >"$tmp/out" || exit $?
test "$(cat "$tmp/out")" = ticked
cd "$root/test/lua/official"

for script in vararg bitwise closure tpack pm attrib calls coroutine db errors events gc gengc goto hooks_db literals locals math nextvar strings trace_db utf8; do
	echo "lua: ${script##*/}.lua"
	"$tmp/lua" "$script.lua"
done

# Upstream's short mode keeps the exhaustive expression and sorting
# workloads inside the default execution budget.
for script in constructs sort; do
    echo "lua: $script.lua (_soft)"
    "$tmp/lua" -e "_soft=true; dofile('$script.lua')"
done

echo "lua: differential.lua"
"$tmp/lua" "$root/test/lua/differential.lua" >"$tmp/actual"
diff -u "$root/test/lua/differential.expected" "$tmp/actual"
if [ -n "${LUA_REFERENCE:-}" ]; then
    "$LUA_REFERENCE" -E -e 'assert(_VERSION == "Lua 5.5")'
    "$LUA_REFERENCE" -E "$root/test/lua/differential.lua" >"$tmp/ref"
    diff -u "$tmp/ref" "$tmp/actual"
fi

printf '%s\n' 'print("stdin")' | "$tmp/lua" >"$tmp/out"
test "$(cat "$tmp/out")" = stdin
if "$tmp/lua" -e 'error("expected")' >"$tmp/out" 2>"$tmp/err"; then
	echo 'lua: expected nonzero status' >&2
	exit 1
fi
grep -qx 'lua:1: expected' "$tmp/err"
"$tmp/lua" -e 'assert(arg[1] == "one" and arg[2] == "two words" and select("#", ...) == 2)' one 'two words'

# Fixture contents from Lua 5.5.1 attrib.lua and files.lua.
cd "$tmp"
mkdir -p libs/P1
echo 'do return {...} end' >libs/names.lua
echo 'B = 15; a = a + 1;' >libs/err.lua
echo 'B =' >libs/synerr.lua
echo "assert(...=='B');require 'A'" >libs/B.lua
echo "package.loaded[...] = 25; require'C'" >libs/C.lua
for name in A.lua B.lua C.lua L XXxX; do
    printf "NAME = '%s'\nREQUIRED = ...\nreturn AA\n" "$name" >>"libs/$name"
done
echo '_ENV = {}; AA = 10; return _ENV' >libs/P1/init.lua
echo '_ENV = {}; AA = 20; return _ENV' >libs/P1/xuxu.lua
echo 'lua: modules.lua'
./lua "$root/test/lua/official/modules.lua"

cat >yield.lua <<'LUA'
local x, z = coroutine.yield(10)
local y = coroutine.yield(20)
return x + y * z
LUA
echo 'if (...) then a = 15; return b, c, d else return _ENV end' >env.lua
printf '\357\273\277# some comment\nreturn 10' >text.lua
printf '\033 return 10' >binary.lua
echo 'lua: files.lua'
./lua "$root/test/lua/official/files.lua"
./lua -e 'assert(dofile("text.lua")==10); assert(not loadfile("missing.lua")); assert(not pcall(dofile,"missing.lua"))'
printf 'return 99' | ./lua -e 'assert(dofile()==99)'
LUA_PATH='libs/?.lua;;' ./lua -e 'assert(require("names")[2]=="libs/names.lua"); assert(require("text")==10)'
LUA_PATH='missing' LUA_PATH_5_5='libs/?.lua' ./lua -e 'assert(require("names")[1]=="names")'

# io.popen and os.execute start /bin/sh (lib/lua/src/shell.gyr), which
# Windows has not: process.lua and os.execute only elsewhere
shell=process
case $(uname -s) in MINGW* | MSYS* | CYGWIN*) shell= ; echo "lua: process.lua and os.execute skipped: no /bin/sh on Windows" ;; esac
for script in io time $shell; do
    echo "lua: $script.lua"
    bounded 20 ./lua "$root/test/lua/official/$script.lua" || exit $?
done
printf '12\nhello\n' | bounded 5 ./lua -e 'assert(io.read("n")==12);assert(io.read()=="");assert(io.read()=="hello")' || exit $?
if [ -n "$shell" ]; then
    bounded 5 ./lua -e 'io.write("before");io.flush();os.execute("printf middle");print("after")' >out || exit $?
    test "$(cat out)" = beforemiddleafter
fi
bounded 5 ./lua -e 'local t=setmetatable({},{__gc=function() print("finalized") end}); pcall(os.exit,0,true);print("unreachable")' >out || exit $?
test "$(cat out)" = finalized
