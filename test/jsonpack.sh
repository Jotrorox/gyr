#!/bin/sh
# Build and run a consumer in a temporary project, including a rebuild
# after changing only the data.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
OUT=$1
export OUT
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-jsonpack.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
app=$tmp/app
data=$tmp/data
bin=$tmp/check
case $(uname -s) in MINGW*|MSYS*|CYGWIN*) bin=$bin.exe ;; esac
mkdir -p "$app/src" "$data/sub"
example=$root/examples/jsonpack
cp "$example/gyr.toml" "$example/gyr.lock" "$app"
cp "$example/src/main.gyr" "$app/src"
cp -R "$example/data/." "$data/"
build_json() {
	src=$1
	shift
	sh "$root/tools/json-build.sh" "$src" "$app" -o "$bin" "$@"
}
build_json "$data" --locked
[ "$("$bin")" = 'Coffee costs 300 cents' ]
printf '%s\n' '{"product":"Tea"}' >"$data/labels/en.json"
build_json "$data"
[ "$("$bin")" = 'Tea costs 300 cents' ]

# Numeric stems have no schema. Index string arrays without reordering
# them. Preserve nulls, duplicates, embedded NULs and mixed arrays.
cat >"$data/42.json" <<'JSON'
["z",null,"blue","a","blue","b","c","d","e","f","g","h","i","j","k","l","prefix:x"]
JSON
cat >"$data/sub/values.json" <<'JSON'
{"a\u0000b":"\ud83c\udf0d","a":"x\u0000y","extra":[false,true,-2147483649,2.25,{},[],"x"]}
JSON
pack=$app/.gyr/data.jpack
tool=$OUT/gyr-json-pack
"$tool" "$data" "$tmp/first"
cat >"$data/sub/values.json" <<'JSON'
{"extra":[false,true,-2147483649,2.25,{},[],"x"],"a":"x\u0000y","a\u0000b":"🌍"}
JSON
"$tool" "$data" "$pack"
cmp "$tmp/first" "$pack"

reject() {
	printf '%s\n' "$1" >"$data/bad.json"
	if "$tool" "$data" "$pack" >"$tmp/log" 2>&1; then
		echo "accepted invalid input: $1" >&2
		exit 1
	fi
	grep -Fq "$2" "$tmp/log" || { cat "$tmp/log"; exit 1; }
	cmp "$tmp/first" "$pack"
}
reject '{"x":1,' 'expected a string key'
reject '{"name":"a","\u006eame":"b"}' 'duplicate object key'
reject '9223372036854775808' 'number exceeds'
reject '1e1000' 'number exceeds'
rm "$data/bad.json"
if "$tool" "$data" "$data/./42.json" >"$tmp/log" 2>&1; then exit 1; fi
grep -q 'different files' "$tmp/log"

# A single input file has the document itself as its root.
"$tool" "$data/42.json" "$app/list.bin"
printf 'true\n' >"$tmp/scalar.json"
"$tool" "$tmp/scalar.json" "$app/scalar.bin"
cat >"$app/src/main.gyr" <<'GYR'
use bytes
use encoding.json.packed
use str

const DATA: [u8] = comptime io.read_bytes(".gyr/data.jpack")
const LIST: [u8] = comptime io.read_bytes("list.bin")
const SCALAR: [u8] = comptime io.read_bytes("scalar.bin")

fn corrupt() {
    // The value's reverse index runs into the root object.
    var b: [u8; 32] = [0; 32]
    bytes.set_u32le(&mut b, 0, 0x31504A47)
    bytes.set_u32le(&mut b, 4, 32)
    bytes.set_u32le(&mut b, 8, 20)
    bytes.set_u32le(&mut b, 12, 0x109)
    bytes.set_u32le(&mut b, 20, 0x108)
    bytes.set_u32le(&mut b, 24, 0xFFFFFFFF)
    bytes.set_u32le(&mut b, 28, 12)
    let root = packed.open(&b).unwrap()
    assert(!root.at(0).exists() && root.key_at(0).is_none())
    bytes.set_u32le(&mut b, 20, 0xFFFFFF08)
    assert(packed.open(&b).is_none())
    bytes.set_u32le(&mut b, 8, 0xFFFFFFFF)
    assert(packed.open(&b).is_none())
}

fn check(items: packed.Value) {
    assert(items.len() == 17 && items.at(1).is_null() && !items.at(17).exists())
    assert(items.index_of("blue").unwrap() == 2 && items.index_of("x").is_none())
    assert(items.index_of("prefix:x").unwrap() == 16)
    assert(items.index_of("a").unwrap() == 3 && items.index_of("z").unwrap() == 0)
}

fn main() {
    corrupt()
    assert(packed.open("").is_none())
    assert(packed.open(&DATA[0..DATA.len() - 1]).is_none())
    assert(packed.open(&SCALAR).unwrap().as_bool().unwrap())
    let root = packed.open(&DATA).unwrap()
    assert(root.len() == 4 && !root.get("missing").exists())
    assert(str.eq(root.key_at(0).unwrap(), "42"))
    check(root.get("42"))
    check(packed.open(&LIST).unwrap())
    let obj = root.get("sub/values")
    assert(str.eq(obj.get("a").as_str().unwrap(), "x\0y"))
    assert(str.eq(obj.get("a\0b").as_str().unwrap(), "🌍"))
    let extra = obj.get("extra")
    assert(!extra.at(0).as_bool().unwrap() && extra.at(1).as_bool().unwrap())
    assert(extra.at(2).as_i64().unwrap() == -2147483649)
    assert(extra.at(3).as_f64().unwrap() == 2.25 && extra.at(3).as_i64().is_none())
    assert(extra.at(4).kind() == packed.Kind.Object && extra.at(5).kind() == packed.Kind.Array)
    assert(extra.index_of("x").unwrap() == 6 && extra.key_at(0).is_none())
}
GYR
build_json "$data"
rm -rf "$data" "$pack" "$app/list.bin" "$app/scalar.bin"
"$bin"
