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
#   5. gyr clean empties a project's .gyr/cache (--prune: only what
#      GYR_CACHE_MAX and GYR_CACHE_DAYS do not keep), and a build that writes
#      entries prunes the directory, at most once a minute;
#   6. a host's executable: built again unchanged it comes from the cache;
#      an edit, a file read at compile time, another option or another name
#      builds it again; a poisoned image is refused; what reports more than
#      the image, or warns, is not cached;
#   7. test --affected selects changed tests and their dependencies;
#   8. nothing is written into the tree.
#
#   sh test/cache/run.sh GYR ROOT

set -u
gyr=$1
root=$2
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-cachetest.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() {
	echo "cache: $*" >&2
	fail=1
}

# the .gyr directories of the tree before (none may appear)
find "$root/test" "$root/std" "$root/bench" -name .gyr -type d 2>/dev/null | sort >"$tmp/dot.before"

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
		if ! GYR_CACHE=$c "$gyr" build $flag "$@" -o "$tmp/$how/$name.$ext" --cache \
			>"$tmp/$name.$how.out" 2>&1; then
			bad "$name: gyr build $* ($how) failed:"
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
build3 debounce --target attiny85 "$root/bench/debounce.gyr"
build3 m328p_async --target atmega328p "$root/test/exec/m328p/async.gyr"
ext=uf2
build3 two_cores --target rp2040 "$root/std/drivers/ws2812/examples/two_cores.gyr"
build3 two_cores_2350 --target rp2350 "$root/std/drivers/ws2812/examples/two_cores.gyr"
ext=bin
build3 c3_blink --target esp32c3 "$root/test/hw/esp32c3/gyr_blink/src/main.gyr"
ext=elf
build3 lru --host linux-aarch64 "$root/bench/goose/lru.gyr"
build3 calc --host macos-aarch64 "$root/bench/goose/calc.gyr"
build3 interp_x64 --host linux-x86_64 "$root/bench/goose/interp.gyr"
sh "$root/bench/cache/gen.sh" "$tmp/synth" 24 3 >/dev/null
build3 synth "$tmp/synth"

# ---- 2. poisoning -------------------------------------------------------------

p=$tmp/synth
c=$tmp/poison
"$gyr" build "$p" --no-cache -o "$tmp/p0.elf" >/dev/null 2>&1 || bad "poison: the first build failed"
GYR_CACHE=$c "$gyr" check --verify "$p" >/dev/null 2>&1 || bad "poison: the first check failed"   # no image yet
# Pick both modules now. The build adds an image that can sort ahead
# of the first module, moving that same module into second place.
set -- "$c"/*/*.mcache
if [ "$#" -lt 2 ]; then
	bad "poison: need two module entries"
else
	entry=$1
	other=$2
	# one byte of the payload changed in place, as an editor would
	printf 'Z' | dd of="$entry" bs=1 seek=100 conv=notrunc 2>/dev/null
	GYR_CACHE=$c "$gyr" build "$p" -o "$tmp/p1.elf" --cache >"$tmp/p1.out" 2>"$tmp/p1.err" ||
		bad "poison: the build after the edit failed"
	grep -q "failed its check (.*its SHA-256 does not match its contents): computed and written again" \
		"$tmp/p1.err" || bad "poison: no warning: $(cat "$tmp/p1.err")"
	grep -q ': poisoned (' "$tmp/p1.out" || bad "poison: the report has no poisoned module"
	grep -q '^cache: [0-9]* hit, 0 computed, 1 poisoned' "$tmp/p1.out" ||
		bad "poison: $(tail -n 1 "$tmp/p1.out")"
	cmp -s "$tmp/p0.elf" "$tmp/p1.elf" || bad "poison: the image differs"
	GYR_CACHE=$c "$gyr" build "$p" -o "$tmp/p2.elf" --cache >"$tmp/p2.out" 2>&1
	grep -q '^cache: [1-9][0-9]* hit, 0 computed, 0 poisoned' "$tmp/p2.out" ||
		bad "poison: written again, not a hit: $(tail -n 1 "$tmp/p2.out")"
	# an entry cut short, and another key's entry under its name
	cp "$other" "$entry" || bad "poison: could not swap module entries"
	GYR_CACHE=$c "$gyr" check "$p" --cache >"$tmp/p3.out" 2>"$tmp/p3.err"
	grep -q 'its key is not its name' "$tmp/p3.err" || bad "poison: a swapped entry: $(cat "$tmp/p3.err")"
	head -c 50 "$other" >"$entry"
	GYR_CACHE=$c "$gyr" check "$p" --cache >"$tmp/p4.out" 2>"$tmp/p4.err"
	grep -q 'shorter than its header' "$tmp/p4.err" || bad "poison: a short entry: $(cat "$tmp/p4.err")"
fi

# One program for two hosts through one cache: its own units' keys are the
# same, but its callees' summaries carry spans in each host's own files of
# std (os.sys's sys.linux.gyr, sys.macos.gyr), which the other host's build
# does not load. Such a span is no span, not a poisoned entry (§3.3); the
# suite once saw the warning here (test/os, test/uring, test/hal_linux).
c=$tmp/hosts
mkdir -p "$tmp/hc" "$tmp/hn"
for h in linux-aarch64 macos-aarch64 linux-aarch64; do
	GYR_CACHE=$c "$gyr" build --host "$h" "$root/test/os/dir.gyr" -o "$tmp/hc/$h" \
		>"$tmp/hosts.out" 2>&1 || bad "hosts: $h: the build failed: $(cat "$tmp/hosts.out")"
	! grep -q 'failed its check' "$tmp/hosts.out" || bad "hosts: $h: $(grep 'failed its check' "$tmp/hosts.out")"
	"$gyr" build --no-cache --host "$h" "$root/test/os/dir.gyr" -o "$tmp/hn/$h" >/dev/null 2>&1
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
GYR_CACHE=$c "$gyr" check "$s" >/dev/null 2>&1
what="nothing changed"
GYR_CACHE=$c "$gyr" check "$s" --cache >"$tmp/s.out" 2>&1
computed
grep -q '^lowering: hit$' "$tmp/s.out" || bad "lowering: unchanged program missed"
what="a line inserted at the top of m5"
{ echo "// moved"; cat "$s/src/m5/m5.gyr"; } >"$tmp/m5.gyr" && cp "$tmp/m5.gyr" "$s/src/m5/m5.gyr"
GYR_CACHE=$c "$gyr" check "$s" --cache >"$tmp/s.out" 2>&1
computed m5
grep -q '^lowering: miss$' "$tmp/s.out" || bad "lowering: changed module hit"
what="the same, again"
GYR_CACHE=$c "$gyr" check "$s" --cache >"$tmp/s.out" 2>&1
computed
sed '1s/moved/notes/' "$tmp/m5.gyr" >"$s/src/m5/m5.gyr"
GYR_CACHE=$c "$gyr" check "$s" --cache >"$tmp/s.out" 2>&1
grep -q '^lowering: hit$' "$tmp/s.out" || bad "lowering: same-width comment missed"
sed '1s/moved/longer/' "$tmp/m5.gyr" >"$s/src/m5/m5.gyr"
GYR_CACHE=$c "$gyr" check "$s" --cache >"$tmp/s.out" 2>&1
grep -q '^lowering: miss$' "$tmp/s.out" || bad "lowering: shifted positions hit"

# a summary that changes: a.pick returns its first argument, then its
# second; b calls it, c calls b, d calls nobody
q=$tmp/pick
mkdir -p "$q/src/a" "$q/src/b" "$q/src/c" "$q/src/d"
printf '[project]\nname = "pick"\n\n[target]\nhost = "linux-aarch64"\n' >"$q/gyr.toml"
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 { x }\n' >"$q/src/a/a.gyr"
cat >"$q/src/b/b.gyr" <<'EOF'
use a

pub fn first() -> u8 {
    let x: u8 = 1
    let y: u8 = 2
    let r = a.pick(&x, &y)
    let v: u8 = r
    v
}
EOF
printf 'use b\n\npub fn twice() -> u8 { b.first() + b.first() }\n' >"$q/src/c/c.gyr"
printf 'pub fn alone(x: &u8) -> u8 { let v: u8 = x\n    v }\n' >"$q/src/d/d.gyr"
cat >"$q/src/main.gyr" <<'EOF'
use c
use d
use os.process

fn main() {
    let k: u8 = 3
    process.exit((c.twice() + d.alone(&k)) as i32)
}
EOF
c=$tmp/pickcache
GYR_CACHE=$c "$gyr" check "$q" >"$tmp/q0.out" 2>&1 || { bad "stale: the pick project does not check:"; cat "$tmp/q0.out" >&2; }
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 { y }\n' >"$q/src/a/a.gyr"
what="a.pick returns y"
GYR_CACHE=$c "$gyr" check "$q" --cache >"$tmp/s.out" 2>&1
computed a b
what="a body that keeps the summary"
printf 'pub fn pick(x: &u8, y: &u8) -> &u8 {\n    y\n}\n' >"$q/src/a/a.gyr"
GYR_CACHE=$c "$gyr" check "$q" --cache >"$tmp/s.out" 2>&1
computed a

# ---- 4. a root error, cached and not ---------------------------------------------

e=$tmp/err
mkdir -p "$e/src/keep"
printf '[project]\nname = "err"\n\n[target]\nhost = "linux-aarch64"\n' >"$e/gyr.toml"
cat >"$e/src/keep/keep.gyr" <<'EOF'
pub struct Holder { pub r: &u8, pub n: u8 }

pub fn put(h: &mut Holder, v: &u8) { h.r = v }
EOF
cat >"$e/src/main.gyr" <<'EOF'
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
GYR_CACHE=$c "$gyr" check "$e" >"$tmp/e0.out" 2>&1 || { bad "error: the clean program does not check:"; cat "$tmp/e0.out" >&2; }
cat >"$e/src/main.gyr" <<'EOF'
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
GYR_CACHE=$c "$gyr" check "$e" --cache >"$tmp/e1.out" 2>"$tmp/e1.err"
s1=$?
"$gyr" check "$e" --no-cache >"$tmp/e2.out" 2>"$tmp/e2.err"
s2=$?
[ "$s1" = "$s2" ] && [ "$s1" != 0 ] || bad "error: exit $s1 with the cache, $s2 without"
cmp -s "$tmp/e1.err" "$tmp/e2.err" || { bad "error: the messages differ:"; diff "$tmp/e1.err" "$tmp/e2.err" >&2; }
grep -q 'outlives it' "$tmp/e1.err" || bad "error: no root error: $(cat "$tmp/e1.err")"
grep -q 'module keep: not cached (the root pass reports an error, so it ran without the cache)' \
	"$tmp/e1.out" || bad "error: the report: $(cat "$tmp/e1.out")"

# ---- 5. gyr clean, and the automatic prune ------------------------------------------

# a project of its own, its cache in its .gyr/cache (no GYR_CACHE)
cl=$tmp/clean
cp -R "$tmp/synth" "$cl"
rm -rf "$cl/.gyr"
entries() { find "$1" -name '*.mcache' 2>/dev/null | wc -l | tr -d ' '; }
(unset GYR_CACHE; cd "$cl" && "$gyr" check >/dev/null 2>&1) || bad "clean: the project does not check"
n0=$(entries "$cl/.gyr/cache")
[ "$n0" -gt 0 ] || bad "clean: no entries in the project's .gyr/cache"
(unset GYR_CACHE; cd "$cl/src" && "$gyr" clean --prune) >"$tmp/cl.out" 2>&1
grep -q "^\.\./\.gyr/cache: removed 0 entries (0 bytes), kept $n0 (" "$tmp/cl.out" ||
	bad "clean --prune under the limits: $(cat "$tmp/cl.out")"
(unset GYR_CACHE; GYR_CACHE_MAX=1 "$gyr" clean --prune "$cl") >"$tmp/cl.out" 2>&1
grep -q ": removed $n0 entries (.*), kept 0 (0 bytes)\$" "$tmp/cl.out" ||
	bad "clean --prune over GYR_CACHE_MAX: $(cat "$tmp/cl.out")"
(unset GYR_CACHE; "$gyr" check "$cl" >/dev/null 2>&1)
mkdir -p "$cl/.gyr/bench"
(unset GYR_CACHE; "$gyr" clean "$cl") >"$tmp/cl.out" 2>&1
grep -q "/\.gyr/cache: removed $n0 entries (" "$tmp/cl.out" || bad "clean: $(cat "$tmp/cl.out")"
[ ! -e "$cl/.gyr/cache" ] && [ -d "$cl/.gyr/bench" ] || bad "clean: removed the wrong things"
rmdir "$cl/.gyr/bench"
(unset GYR_CACHE; "$gyr" clean "$cl") >/dev/null 2>&1 || bad "clean: an empty cache is no error"
[ ! -e "$cl/.gyr" ] || bad "clean: an empty .gyr stayed"
(unset GYR_CACHE; "$gyr" clean "$tmp") >"$tmp/cl.out" 2>&1 && bad "clean: no project, and no error"
grep -q 'no gyr.toml at or above' "$tmp/cl.out" || bad "clean: no project: $(cat "$tmp/cl.out")"
GYR_CACHE=off "$gyr" clean "$cl" | grep -q 'the cache is off' || bad "clean: GYR_CACHE=off"
GYR_CACHE_MAX=lots "$gyr" clean --prune "$cl" >"$tmp/cl.out" 2>&1 && bad "clean: a bad GYR_CACHE_MAX"
grep -q "GYR_CACHE_MAX='lots' is not a size" "$tmp/cl.out" || bad "clean: $(cat "$tmp/cl.out")"

# a build that wrote entries prunes its directory, then not again for a minute
c=$tmp/autoprune
GYR_CACHE=$c GYR_CACHE_MAX=1 "$gyr" check "$cl" --cache >"$tmp/ap.out" 2>&1
grep -q '^cache: pruned [1-9][0-9]* entries (' "$tmp/ap.out" || bad "prune: $(tail -n 2 "$tmp/ap.out")"
[ "$(entries "$c")" = 0 ] || bad "prune: $(entries "$c") entries over a cap of 1 byte"
GYR_CACHE=$c GYR_CACHE_MAX=1 "$gyr" check "$cl" --cache >"$tmp/ap.out" 2>&1
! grep -q '^cache: pruned' "$tmp/ap.out" || bad "prune: twice in a minute"
[ "$(entries "$c")" = "$n0" ] || bad "prune: $(entries "$c") entries, not $n0, after the second build"
GYR_CACHE=$c GYR_CACHE_MAX=bad "$gyr" check "$cl" --no-cache >"$tmp/ap.out" 2>&1
! grep -q 'GYR_CACHE_MAX' "$tmp/ap.out" || bad "prune: a build without the cache read GYR_CACHE_MAX"

# ---- 6. a host's executable ----------------------------------------------------------

i=$tmp/image
c=$tmp/imagecache
mkdir -p "$i/src" "$tmp/other"
printf '[project]\nname = "image"\n\n[target]\nhost = "linux-aarch64"\n' >"$i/gyr.toml"
printf 'A' >"$i/letter.txt"
cat >"$i/src/main.gyr" <<'EOF'
use os.process

const LETTER = comptime io.read_bytes("letter.txt")

fn sum(xs: &[u8]) -> u32 {
    var t: u32 = 0
    for x in xs { t += x as u32 }
    t
}

fn main() {
    process.exit(sum(&LETTER) as i32)
}
EOF
# Lowering must use the value read, even when the path and size stay
# the same. A malformed record never justifies skipping the checks.
lowering() {
	if ! GYR_CACHE=$tmp/lowercache "$gyr" check --cache "$i" >"$tmp/lower.out" 2>&1 ||
	   ! grep -q "^lowering: $1$" "$tmp/lower.out"; then
		bad "lowering: expected $1: $(tail -n 3 "$tmp/lower.out")"
	fi
}
lowering miss
lowering hit
find "$tmp/lowercache" -name '*.mcache' | while IFS= read -r entry; do
	[ "$(dd if="$entry" bs=1 skip=8 count=1 2>/dev/null | od -An -tu1 | tr -d ' ')" = 4 ] || continue
	printf 'bad' >"$entry"
done
lowering miss
printf 'B' >"$i/letter.txt"
lowering miss
printf 'A' >"$i/letter.txt"
lowering hit

# A successful lowering cannot suppress an event error from an edit.
events=$root/test/exec/full/events
mkdir "$tmp/check-events"
cp "$events/gyr.toml" "$tmp/check-events/"
source_file=$tmp/check-events/main.gyr
cp "$events/ok_stored.gyr" "$source_file"
GYR_CACHE=$tmp/lowercache "$gyr" check "$source_file" || bad "lowering: valid waiters rejected"
sed 's/sig: &T/sig: \&S/' "$events/ok_stored.gyr" >"$source_file"
for attempt in 1 2; do
	GYR_CACHE=$tmp/lowercache "$gyr" check "$source_file" >"$tmp/events.out" 2>&1
	if [ "$?" != 1 ] || ! grep -q 'has two waiters' "$tmp/events.out"; then
		bad "lowering: missing waiter error on check $attempt: $(cat "$tmp/events.out")"
	fi
	if ! GYR_CACHE=$tmp/lowercache "$gyr" check "$events/warn_unfollowed.gyr" >"$tmp/events.out" 2>&1 ||
	   ! grep -q 'warning: the two-waiters check' "$tmp/events.out"; then
		bad "lowering: missing waiter warning on check $attempt"
	fi
done

# image WANT WHAT ARGS...: builds $i with the cache and without; the report's
# image line starts with WANT, and both files are the same
image() {
	want=$1
	what=$2
	shift 2
	out=$tmp/i.elf
	[ "$what" = "another name" ] && out=$tmp/i2.elf
	GYR_CACHE=$c "$gyr" build "$i" --cache "$@" -o "$out" >"$tmp/i.out" 2>"$tmp/i.err" ||
		bad "image: $what: the build failed: $(cat "$tmp/i.err")"
	grep -q "^image: $want" "$tmp/i.out" || bad "image: $what: want '$want': $(grep '^image' "$tmp/i.out")"
	"$gyr" build "$i" --no-cache "$@" -o "$tmp/other/${out##*/}" >"$tmp/i0.out" 2>"$tmp/i0.err" ||
		bad "image: $what: uncached build failed: $(cat "$tmp/i0.err")"
	cmp -s "$out" "$tmp/other/${out##*/}" || bad "image: $what: not the image built without the cache"
	case $(uname -s) in
	MINGW*|MSYS*|CYGWIN*) ;;   # no POSIX execute bit
	*) [ -x "$out" ] || bad "image: $what: not executable" ;;
	esac
}
image computed "the first build"
image hit "nothing changed"
grep -q "linux-aarch64 ELF64, static, [0-9]* bytes" "$tmp/i.out" || bad "image: a hit's line: $(tail -n 1 "$tmp/i.out")"
image computed "--release" --release
image hit "--release again" --release
image hit "without --release again"
image computed "another host" --host macos-aarch64
image hit "another host again" --host macos-aarch64
image computed "--check-roots" --check-roots
image computed "another name" --host macos-aarch64
printf 'B' >"$i/letter.txt"
image computed "a file read at compile time changed"
printf 'A' >"$i/letter.txt"
image hit "and changed back"
sed 's/t += x as u32/t += x as u32 + 1/' "$i/src/main.gyr" >"$tmp/main.gyr" && cp "$tmp/main.gyr" "$i/src/main.gyr"
image computed "a source changed"
echo '# a comment' >>"$i/gyr.toml"
image computed "gyr.toml changed"
image "not cached (--asm, --debug or --prof)" "--debug" --debug
image "not cached (the passes report what they do)" "-v" -v
# Change the first character of each image description. Kind 2 at
# offset 8 identifies images. The description follows the header and
# a single byte for its length.
find "$c" -name '*.mcache' | while IFS= read -r e; do
	[ "$(dd if="$e" bs=1 skip=8 count=1 2>/dev/null | od -An -tu1 | tr -d ' ')" = 2 ] || continue
	printf 'Z' |
		dd of="$e" bs=1 seek=89 conv=notrunc 2>/dev/null
done
image poisoned "an entry edited"
grep -q "the cache's entry for the image failed its check (.*SHA-256.*): computed and written again" "$tmp/i.err" ||
	bad "image: poisoned, and no warning: $(cat "$tmp/i.err")"
image hit "written again"

# Two reads can exchange contents without changing the sorted list of
# canonical files in gyr.lock. Only the first value goes into the image.
printf 'B' >"$i/second.txt"
if ln -s letter.txt "$i/first" && [ -L "$i/first" ] && ln -s second.txt "$i/last"; then
	sed 's/"letter.txt"/"first"/' "$i/src/main.gyr" >"$tmp/links.gyr"
	echo 'const _LAST = comptime io.read_bytes("last")' >>"$tmp/links.gyr"
	cp "$tmp/links.gyr" "$i/src/main.gyr"
	image computed "two symlinks"
	cp "$i/gyr.lock" "$tmp/before.lock"
	mv "$i/first" "$i/swap" && mv "$i/last" "$i/first" && mv "$i/swap" "$i/last"
	image computed "symlinks exchanged"
	cmp -s "$tmp/before.lock" "$i/gyr.lock" || bad "image: exchanging links changed gyr.lock"
	image hit "symlinks unchanged"
fi

# A warning from an IR pass must be printed even on the second build.
for attempt in 1 2; do
	GYR_CACHE=$c "$gyr" build --cache --host linux-aarch64 "$root/test/exec/full/events/warn_unfollowed.gyr" \
		-o "$tmp/warn" >"$tmp/warn.out" 2>"$tmp/warn.err" || bad "image: warning build $attempt failed"
	if ! grep -q '^image: not cached (the build warns)' "$tmp/warn.out" ||
	   ! grep -q 'warning: the two-waiters check' "$tmp/warn.err"; then
		bad "image: warning build $attempt"
	fi
done

# ---- 7. affected-test selection ---------------------------------------------------
# Two suites share a manifest. Only the first uses nested -> helper and
# input.txt. Its source map must not leak into the second suite's key.
a=$tmp/affected
mkdir -p "$a/src/helper" "$a/src/nested" "$a/a/tests" "$a/b/tests"
printf '[project]\nname = "affected"\n[target]\ndevice = "attiny85"\n' >"$a/gyr.toml"
printf 'pub fn value() -> u8 { 1 }\n' >"$a/src/helper/helper.gyr"
printf 'use helper\npub fn value() -> u8 { helper.value() }\n' >"$a/src/nested/nested.gyr"
printf 'X' >"$a/input.txt"
cat >"$a/a/tests/first.gyr" <<'EOF'
use nested

const DATA = comptime io.read_bytes("input.txt")

#[test]
fn first() {
    assert(nested.value() != 0 && DATA[0] != 0)
}
EOF
printf '#[test]\nfn second() { assert(true) }\n' >"$a/b/tests/second.gyr"
c=$tmp/testcache
affected() {
	want=$1
	skipped=$2
	shift 2
	GYR_CACHE=$c "$gyr" test --affected "$a" "$@" >"$tmp/tests.out" 2>&1
	status=$?
	got=$(awk '/^(ok|FAIL) / {print $2}' "$tmp/tests.out" | paste -sd ' ' -)
	unchanged=$(grep -c '^skip .*: unchanged$' "$tmp/tests.out")
	if [ "$got" != "$want" ] || [ "$unchanged" != "$skipped" ] || [ "$status" != 0 ]; then
		bad "affected $*: wanted '$want', $skipped skipped: $(cat "$tmp/tests.out")"
	fi
}
affected "first second" 0
affected "" 2
case "$(uname -s) $(uname -m)" in
"Darwin arm64" | "Linux aarch64" | "Linux x86_64")
	affected "first second" 0 --host native
	affected "" 2 --host native
	;;
esac
find "$c" -name '*.mcache' | while IFS= read -r entry; do
	[ "$(dd if="$entry" bs=1 skip=8 count=1 2>/dev/null | od -An -tu1 | tr -d ' ')" = 3 ] || continue
	printf 'bad' >"$entry"
done
affected "first second" 0
affected first 0 --filter first
affected "first second" 0 --no-cache
affected "" 2
printf 'pub fn value() -> u8 { 2 }\n' >"$a/src/helper/helper.gyr"
affected first 1
affected "" 2
printf 'Y' >"$a/input.txt"
affected first 1
printf '#[test]\nfn third() { assert(true) }\n' >"$a/b/tests/third.gyr"
affected "second third" 1
rm "$a/b/tests/third.gyr"
affected second 1
echo '# manifest edit' >>"$a/gyr.toml"
affected "first second" 0
affected "first second" 0 --target rp2040
affected "" 2 --target rp2040
affected "" 2
affected "first second" 0 --until 2s
affected "" 2 --until 2s
affected "first second" 0
printf 'pub fn value() -> u8 { 0 }\n' >"$a/src/helper/helper.gyr"
for attempt in 1 2; do
	GYR_CACHE=$c "$gyr" test --affected "$a" >"$tmp/tests.out" 2>&1
	if [ "$?" != 1 ] || ! grep -q '^result .*0 passed, 1 failed' "$tmp/tests.out"; then
		bad "affected: failed test on try $attempt: $(cat "$tmp/tests.out")"
	fi
done
printf 'pub fn value() -> u8 { 2 }\n' >"$a/src/helper/helper.gyr"
affected first 1
affected "" 2
if ! GYR_CACHE=$c "$gyr" test "$a" >"$tmp/tests.out" 2>&1 ||
   ! grep -q '^result .*2 passed, 0 failed' "$tmp/tests.out"; then
	bad "affected: skipped plain test"
fi
if "$gyr" check --affected "$a/a/tests/first.gyr" >"$tmp/tests.out" 2>&1; then
	bad "affected: accepted --affected on check"
fi
mkdir "$tmp/standalone"
cp "$a/b/tests/second.gyr" "$tmp/standalone/"
(
	unset GYR_CACHE
	cd "$tmp/standalone" || exit 1
	"$gyr" test --affected second.gyr && "$gyr" test --affected second.gyr >out &&
		grep -q '^skip .*: unchanged$' out && "$gyr" clean && [ ! -d .gyr/cache ]
) >"$tmp/tests.out" 2>&1 || bad "affected: projectless test or clean failed: $(cat "$tmp/tests.out")"

# One image with three selectors. Changing the length of one body must
# not mark later bodies as changed. The middle selector calls through a
# method and two modules. The last shares just the local helper with it.
mkdir -p "$a/tests"
rm -rf "$a/a" "$a/b"
cases=$a/tests/cases.gyr
cat >"$cases" <<'EOF'
use nested

fn initial() -> u8 { 1 }
const VALUE: u8 = comptime initial()
struct Data { field: u8 }
fn adjust(x: u8) -> u8 { x + 1 }
fn read(d: &Data) -> u8 { adjust(d.field) }

#[test]
fn first() { assert(VALUE > 0) }
#[test]
fn middle() {
    let d = Data { field: nested.value() }
    assert(d.read() > 0)
}
#[test]
fn last() { assert(adjust(1) > 0) }
EOF
edit_cases() {
	sed "$1" "$cases" >"$tmp/edited" && cp "$tmp/edited" "$cases"
}
selectors() {
	affected "first middle last" 0 "$@"
	affected "" 1 "$@"
	edit_cases 's/adjust(1)/adjust(11)/'
	affected last 1 "$@"
	affected "" 1 "$@"
	edit_cases 's/adjust(11)/adjust(1)/'
	affected first 0 "$@" --filter first
	affected last 1 "$@"
	# A failing last test catches a runner that re-numbers it to zero.
	edit_cases 's/adjust(1) > 0/adjust(1) == 0/'
	GYR_CACHE=$c "$gyr" test --affected "$a" "$@" >"$tmp/tests.out" 2>&1
	if [ "$?" != 1 ] || ! grep -q '^FAIL *last ' "$tmp/tests.out" ||
	   ! grep -q '^result .*0 passed, 1 failed' "$tmp/tests.out"; then
		bad "affected $*: wrong selector: $(cat "$tmp/tests.out")"
	fi
	edit_cases 's/adjust(1) == 0/adjust(1) > 0/'
	affected "first middle last" 0 "$@"
}
selectors
selectors --target rp2040
case "$(uname -s) $(uname -m)" in
"Darwin arm64" | "Linux aarch64" | "Linux x86_64") selectors --host native ;;
esac
edit_cases 's/x + 1/x + 11/'
affected "middle last" 1
edit_cases 's/adjust(d.field)/adjust(d.field + 1)/'
affected middle 1
printf 'pub fn value() -> u8 { 3 }\n' >"$a/src/helper/helper.gyr"
affected middle 1
affected "" 1
edit_cases 's/initial() -> u8 { 1 }/initial() -> u8 { 2 }/'
affected "first middle last" 0
edit_cases 's/field: u8/pub field: u8/'
affected "first middle last" 0
sed '/^fn last/d' "$cases" | sed '$d' >"$tmp/edited" && cp "$tmp/edited" "$cases"
affected "first middle" 0
affected "" 1
# is_reachable observes the entire image. Changing the other test can
# change this test's answer even though it never calls read itself.
edit_cases 's/assert(VALUE > 0)/assert(VALUE > 0 \&\& is_reachable(read))/'
affected "first middle" 0
edit_cases 's/adjust(d.field + 1)/adjust(d.field + 2)/'
affected "first middle" 0
affected "" 1

# Initializer edits follow reads through an import and a local helper.
# A second global reading the constant makes the value a shared input.
printf 'pub const STEP: u8 = 1\npub fn value() -> u8 { STEP }\n' >"$a/src/helper/helper.gyr"
cat >"$cases" <<'EOF'
use nested
static var LIMIT: u8 = 3
fn read() -> u8 { LIMIT }
#[test]
fn first() { assert(nested.value() > 0) }
#[test]
fn second() { assert(read() > 0) }
EOF
affected "first second" 0
printf 'pub const STEP: u8 = 12\npub fn value() -> u8 { STEP }\n' >"$a/src/helper/helper.gyr"
affected first 1
edit_cases 's/LIMIT: u8 = 3/LIMIT: u8 = 4/'
affected second 1
printf 'pub const STEP: u8 = 1\nconst BOTH: u8 = STEP + 1\npub fn value() -> u8 { BOTH }\n' >"$a/src/helper/helper.gyr"
affected "first second" 0
printf 'pub const STEP: u8 = 2\nconst BOTH: u8 = STEP + 1\npub fn value() -> u8 { BOTH }\n' >"$a/src/helper/helper.gyr"
affected "first second" 0

# The 32-bit selector must survive narrowing the run list to one case.
awk 'BEGIN { for (i = 0; i < 257; i++) printf "#[test]\nfn case_%d() { assert(true) }\n", i }' >"$cases"
if ! GYR_CACHE=$c "$gyr" test --affected "$a" --target rp2040 >"$tmp/tests.out" 2>&1 ||
   ! grep -q '^result .*257 passed, 0 failed' "$tmp/tests.out"; then
	bad "affected: wide suite failed: $(tail "$tmp/tests.out")"
fi
edit_cases '/case_256/s/true/false/'
GYR_CACHE=$c "$gyr" test --affected "$a" --target rp2040 >"$tmp/tests.out" 2>&1
if [ "$?" != 1 ] || ! grep -q '^FAIL *case_256 ' "$tmp/tests.out" ||
   ! grep -q '^result .*0 passed, 1 failed' "$tmp/tests.out"; then
	bad "affected: wrong wide selector: $(tail "$tmp/tests.out")"
fi

# Git for Windows cannot signal the native process with POSIX kill.
case $(uname -s) in
MINGW* | MSYS* | CYGWIN*) ;;
*) sh "$root/test/cache/watch.sh" "$gyr" "$root" || bad "test --watch" ;;
esac

# ---- 8. nothing in the tree --------------------------------------------------------

find "$root/test" "$root/std" "$root/bench" -name .gyr -type d 2>/dev/null | sort >"$tmp/dot.after"
cmp -s "$tmp/dot.before" "$tmp/dot.after" || { bad "a .gyr directory appeared in the tree:"; diff "$tmp/dot.before" "$tmp/dot.after" >&2; }

[ "$fail" = 0 ] && echo "cache: $n programs cold, warm and without the cache alike; poisoning, stale keys, a root error, clean and prune, executables, affected tests"
exit "$fail"
