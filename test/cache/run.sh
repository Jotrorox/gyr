#!/bin/sh
# The cache end to end (docs/cache.md §9):
#   1. a sample of the tree's programs (parts and hosts, files and projects)
#      and the synthetic project, small: each built cold, warm and with
#      --no-cache, the three images byte for byte the same, the warm build
#      a hit for every module it caches;
#   2. poisoning: an entry edited by hand is refused with a warning, the
#      report says poisoned, the image is the same, and the next build hits;
#   3. stale keys: an edit that moves a module's text recomputes that module
#      alone; an edit that changes a function's summary recomputes its module
#      and the module that calls it, and nothing else;
#   4. a root error in a program whose modules are cached prints exactly what
#      the program without the cache prints;
#   5. nothing is written into the tree.
#
#   sh test/cache/run.sh MOTE ROOT

set -u
mote=$1
root=$2
case $mote in /*) ;; *) mote=$(pwd)/$mote ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/mote-cachetest.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() {
	echo "cache: $*" >&2
	fail=1
}

# the .mote directories of the tree before (none may appear)
find "$root/test" "$root/std" "$root/bench" -name .mote -type d 2>/dev/null | sort >"$tmp/dot.before"

# ---- 1. cold, warm, without -------------------------------------------------

# build NAME ARGS...: the image three ways into $tmp/{cold,warm,none}/NAME.EXT
# (one name: a Mach-O's signature names its file)
mkdir -p "$tmp/cold" "$tmp/warm" "$tmp/none"
n=0
build3() {
	name=$1
	shift
	n=$((n + 1))
	c=$tmp/c$n
	for how in cold warm none; do
		flag=
		[ "$how" = none ] && flag=--no-cache
		# shellcheck disable=SC2086
		if ! MOTE_CACHE=$c "$mote" build $flag "$@" -o "$tmp/$how/$name.$ext" --cache \
			>"$tmp/$name.$how.out" 2>&1; then
			bad "$name: mote build $* ($how) failed:"
			sed 's/^/    /' "$tmp/$name.$how.out" >&2
			return
		fi
	done
	cmp -s "$tmp/cold/$name.$ext" "$tmp/warm/$name.$ext" || bad "$name: the warm image differs from the cold one"
	cmp -s "$tmp/cold/$name.$ext" "$tmp/none/$name.$ext" || bad "$name: the image without the cache differs"
	grep -q '^cache: 0 hit' "$tmp/$name.cold.out" || bad "$name: the cold build hit:$(tail -n 1 "$tmp/$name.cold.out")"
	grep -q '^cache: [1-9][0-9]* hit, 0 computed, 0 poisoned' "$tmp/$name.warm.out" ||
		bad "$name: the warm build was not all hits: $(tail -n 1 "$tmp/$name.warm.out")"
	grep -q '^cache: off (--no-cache)' "$tmp/$name.none.out" || bad "$name: --no-cache used the cache"
}

ext=hex
build3 accept "$root/test/hw/attiny85/accept"
build3 debounce --target attiny85 "$root/bench/debounce.mt"
build3 m328p_async --target atmega328p "$root/test/exec/m328p/async.mt"
ext=uf2
build3 two_cores --target rp2040 "$root/std/drivers/ws2812/examples/two_cores.mt"
build3 two_cores_2350 --target rp2350 "$root/std/drivers/ws2812/examples/two_cores.mt"
ext=bin
build3 c3_blink --target esp32c3 "$root/test/hw/esp32c3/mote_blink/src/main.mt"
ext=elf
build3 lru --host linux-aarch64 "$root/bench/goose/lru.mt"
build3 calc --host macos-aarch64 "$root/bench/goose/calc.mt"
build3 interp_x64 --host linux-x86_64 "$root/bench/goose/interp.mt"
sh "$root/bench/cache/gen.sh" "$tmp/synth" 24 3 >/dev/null
build3 synth "$tmp/synth"

# ---- 2. poisoning -------------------------------------------------------------

p=$tmp/synth
c=$tmp/poison
MOTE_CACHE=$c "$mote" build "$p" -o "$tmp/p0.elf" >/dev/null 2>&1 || bad "poison: the first build failed"
entry=$(find "$c" -name '*.mcache' | sort | head -n 1)
if [ -z "$entry" ]; then
	bad "poison: no entry written"
else
	# one byte of the payload changed in place, as an editor would
	printf 'Z' | dd of="$entry" bs=1 seek=100 conv=notrunc 2>/dev/null
	MOTE_CACHE=$c "$mote" build "$p" -o "$tmp/p1.elf" --cache >"$tmp/p1.out" 2>"$tmp/p1.err" ||
		bad "poison: the build after the edit failed"
	grep -q "failed its check (.*its SHA-256 does not match its contents): computed and written again" \
		"$tmp/p1.err" || bad "poison: no warning: $(cat "$tmp/p1.err")"
	grep -q ': poisoned (' "$tmp/p1.out" || bad "poison: the report has no poisoned module"
	grep -q '^cache: [0-9]* hit, 0 computed, 1 poisoned' "$tmp/p1.out" ||
		bad "poison: $(tail -n 1 "$tmp/p1.out")"
	cmp -s "$tmp/p0.elf" "$tmp/p1.elf" || bad "poison: the image differs"
	MOTE_CACHE=$c "$mote" build "$p" -o "$tmp/p2.elf" --cache >"$tmp/p2.out" 2>&1
	grep -q '^cache: [1-9][0-9]* hit, 0 computed, 0 poisoned' "$tmp/p2.out" ||
		bad "poison: written again, not a hit: $(tail -n 1 "$tmp/p2.out")"
	# an entry cut short, and another key's entry under its name
	other=$(find "$c" -name '*.mcache' | sort | sed -n 2p)
	cp "$other" "$entry"
	MOTE_CACHE=$c "$mote" check "$p" --cache >"$tmp/p3.out" 2>"$tmp/p3.err"
	grep -q 'its key is not its name' "$tmp/p3.err" || bad "poison: a swapped entry: $(cat "$tmp/p3.err")"
	head -c 50 "$other" >"$entry"
	MOTE_CACHE=$c "$mote" check "$p" --cache >"$tmp/p4.out" 2>"$tmp/p4.err"
	grep -q 'shorter than its header' "$tmp/p4.err" || bad "poison: a short entry: $(cat "$tmp/p4.err")"
fi

# One program for two hosts through one cache: its own units' keys are the
# same, but its callees' summaries carry spans in each host's own files of
# std (os.sys's sys.linux.mt, sys.macos.mt), which the other host's build
# does not load. Such a span is no span, not a poisoned entry (§3.3); the
# suite once saw the warning here (test/os, test/uring, test/hal_linux).
c=$tmp/hosts
mkdir -p "$tmp/hc" "$tmp/hn"
for h in linux-aarch64 macos-aarch64 linux-aarch64; do
	MOTE_CACHE=$c "$mote" build --host "$h" "$root/test/os/dir.mt" -o "$tmp/hc/$h" \
		>"$tmp/hosts.out" 2>&1 || bad "hosts: $h: the build failed: $(cat "$tmp/hosts.out")"
	! grep -q 'failed its check' "$tmp/hosts.out" || bad "hosts: $h: $(grep 'failed its check' "$tmp/hosts.out")"
	"$mote" build --no-cache --host "$h" "$root/test/os/dir.mt" -o "$tmp/hn/$h" >/dev/null 2>&1
	cmp -s "$tmp/hc/$h" "$tmp/hn/$h" || bad "hosts: $h: the image differs without the cache"
done

# ---- 3. stale keys --------------------------------------------------------------

# computed MODULES...: the --cache report of the last check computed exactly these
computed() {
	got=$(grep ': computed$' "$tmp/s.out" | sed 's/^module \([^:]*\): computed$/\1/' | sort | tr '\n' ' ')
	want=
	[ $# -gt 0 ] && want=$(printf '%s\n' "$@" | sort | tr '\n' ' ')
	[ "$got" = "$want" ] || bad "stale: $what: computed '$got', want '$want'"
}

s=$tmp/stale
sh "$root/bench/cache/gen.sh" "$s" 16 2 >/dev/null
c=$tmp/stalecache
MOTE_CACHE=$c "$mote" check "$s" >/dev/null 2>&1
what="nothing changed"
MOTE_CACHE=$c "$mote" check "$s" --cache >"$tmp/s.out" 2>&1
computed
what="a line inserted at the top of m5"
{ echo "// moved"; cat "$s/src/m5/m5.mt"; } >"$tmp/m5.mt" && cp "$tmp/m5.mt" "$s/src/m5/m5.mt"
MOTE_CACHE=$c "$mote" check "$s" --cache >"$tmp/s.out" 2>&1
computed m5
what="the same, again"
MOTE_CACHE=$c "$mote" check "$s" --cache >"$tmp/s.out" 2>&1
computed

# a summary that changes: a.pick returns its first argument, then its
# second; b calls it, c calls b, d calls nobody
q=$tmp/pick
mkdir -p "$q/src/a" "$q/src/b" "$q/src/c" "$q/src/d"
printf '[project]\nname = "pick"\n\n[target]\nhost = "linux-aarch64"\n' >"$q/mote.toml"
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 { x }\n' >"$q/src/a/a.mt"
cat >"$q/src/b/b.mt" <<'EOF'
use a

pub fn first() -> u8 {
    let x: u8 = 1
    let y: u8 = 2
    let r = a.pick(&x, &y)
    let v: u8 = r
    v
}
EOF
printf 'use b\n\npub fn twice() -> u8 { b.first() + b.first() }\n' >"$q/src/c/c.mt"
printf 'pub fn alone(x: &u8) -> u8 { let v: u8 = x\n    v }\n' >"$q/src/d/d.mt"
cat >"$q/src/main.mt" <<'EOF'
use c
use d
use os.process

fn main() {
    let k: u8 = 3
    process.exit((c.twice() + d.alone(&k)) as i32)
}
EOF
c=$tmp/pickcache
MOTE_CACHE=$c "$mote" check "$q" >"$tmp/q0.out" 2>&1 || { bad "stale: the pick project does not check:"; cat "$tmp/q0.out" >&2; }
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 { y }\n' >"$q/src/a/a.mt"
what="a.pick returns y"
MOTE_CACHE=$c "$mote" check "$q" --cache >"$tmp/s.out" 2>&1
computed a b
what="a body that keeps the summary"
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 {\n    y\n}\n' >"$q/src/a/a.mt"
MOTE_CACHE=$c "$mote" check "$q" --cache >"$tmp/s.out" 2>&1
computed a

# ---- 4. a root error, cached and not ---------------------------------------------

e=$tmp/err
mkdir -p "$e/src/keep"
printf '[project]\nname = "err"\n\n[target]\nhost = "linux-aarch64"\n' >"$e/mote.toml"
cat >"$e/src/keep/keep.mt" <<'EOF'
pub struct Holder { pub r: &u8, pub n: u8 }

pub fn put(h: &mut Holder, v: &u8) { h.r = v }
EOF
cat >"$e/src/main.mt" <<'EOF'
use keep
use os.process

fn main() {
    let x: u8 = 0
    var h = keep.Holder { r: &x, n: 0 }
    keep.put(&mut h, &x)
    process.exit(h.n as i32)
}
EOF
c=$tmp/errcache
MOTE_CACHE=$c "$mote" check "$e" >"$tmp/e0.out" 2>&1 || { bad "error: the clean program does not check:"; cat "$tmp/e0.out" >&2; }
cat >"$e/src/main.mt" <<'EOF'
use keep
use os.process

fn main() {
    let x: u8 = 0
    var h = keep.Holder { r: &x, n: 0 }
    {
        let y: u8 = 1
        keep.put(&mut h, &y)
    }
    process.exit(h.n as i32)
}
EOF
MOTE_CACHE=$c "$mote" check "$e" --cache >"$tmp/e1.out" 2>"$tmp/e1.err"
s1=$?
"$mote" check "$e" --no-cache >"$tmp/e2.out" 2>"$tmp/e2.err"
s2=$?
[ "$s1" = "$s2" ] && [ "$s1" != 0 ] || bad "error: exit $s1 with the cache, $s2 without"
cmp -s "$tmp/e1.err" "$tmp/e2.err" || { bad "error: the messages differ:"; diff "$tmp/e1.err" "$tmp/e2.err" >&2; }
grep -q 'outlives it' "$tmp/e1.err" || bad "error: no root error: $(cat "$tmp/e1.err")"
grep -q 'module keep: not cached (the root pass reports an error, so it ran without the cache)' \
	"$tmp/e1.out" || bad "error: the report: $(cat "$tmp/e1.out")"

# ---- 5. nothing in the tree --------------------------------------------------------

find "$root/test" "$root/std" "$root/bench" -name .mote -type d 2>/dev/null | sort >"$tmp/dot.after"
cmp -s "$tmp/dot.before" "$tmp/dot.after" || { bad "a .mote directory appeared in the tree:"; diff "$tmp/dot.before" "$tmp/dot.after" >&2; }

[ "$fail" = 0 ] && echo "cache: $n programs cold, warm and without the cache alike; poisoning, stale keys, a root error"
exit "$fail"
