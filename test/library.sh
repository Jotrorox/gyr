#!/bin/sh
# Library tooling against installed roots, a temporary project and a private
# two-revision repository. No dependency fetch or machine-specific baseline.
set -eu
gyr=$1
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$(pwd)/$gyr ;; esac
root=$2
tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-library.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
export GYR_STD="$root/std" GYR_LIB="$root/lib"
"$gyr" lib list >out
grep -q '^mqtt ' out
"$gyr" lib search DATABASE --json >out
grep -q '"name":"mysql"' out
grep -q '"name":"postgres"' out
"$gyr" lib info postgres --json >out
grep -Fq '"features":["net.tls"]' out
grep -Fq '"modules":["postgres"]' out
"$gyr" lib info audio >out
grep -q 'linux/SDL3' out
"$gyr" lib doctor --json >out
grep -q '"ok":true' out
"$gyr" new app >/dev/null
cd app
printf '\n[deps] # keep\n# keep this too\n\n[std]\nfeatures = { net = ["tls"] }\n' >>gyr.toml
cp gyr.toml orig
"$gyr" lib add gui img --json >out
grep -Fq '"added":["gui","img"]' out
cp gyr.toml saved
"$gyr" lib add img
if "$gyr" lib add search absent --json >out; then exit 1; fi
grep -q '"ok":false' out
cmp saved gyr.toml
"$gyr" lib tree --json >out
grep -Fq '"dependencies":["gfx","game"]' out
"$gyr" lib doctor >out
grep -q 'Dependencies OK' out
(cd src && "$gyr" lib remove img)
"$gyr" lib tree >out
grep -q 'game -> img' out
"$gyr" lib remove gui
cmp orig gyr.toml
mkdir embedded
(cd embedded && printf '[project]\nname = "small"\n[target]\ndevice = "attiny85"\n' >gyr.toml &&
    "$gyr" lib add img && ! "$gyr" lib doctor --json >out && grep -q 'incompatible' out)
printf '\n[deps]\nother = { path = "../missing" }\n' >>gyr.toml
if "$gyr" lib doctor --json >out; then exit 1; fi
grep -q 'missing' out
if "$gyr" lib remove other --json >out; then exit 1; fi
cp orig gyr.toml
"$gyr" lib matrix raft --targets attiny85,rp2040 --json >out
grep -q '"status":"incompatible"' out
grep -q '"status":"passed"' out
grep -Eq '"flash":[1-9].*"ram":[1-9].*"stack":[1-9].*"data_stack":[1-9]' out
# Exercise the small AVR's actual spill, SRAM, flash and data-stack limits.
"$gyr" lib matrix raft --targets atmega328p --json >out
grep -Fq '"status":"passed"' out
grep -Fq '"compiled":true,"ran":true,"passed":3,"failed":0' out
if "$gyr" lib matrix img --targets invalid --json >out; then exit 1; fi
grep -q 'unknown target' out
"$gyr" size --lib mqtt --host linux-aarch64 --json >out
grep -Eq '"compiled":true,"ran":false.*"image":[1-9]' out
"$gyr" lib matrix quic --targets linux-aarch64 >out
grep -q 'missing test fixture' out
"$gyr" size --lib quic --host windows-x86_64 --json >out
grep -Fq '"compiled":true' out
# A standalone QUIC image uses the platform socket and trust APIs only.
mkdir -p "$tmp/win/src"
printf '[project]\nname = "win_quic"\n[std]\nfeatures = { net = ["tls"] }\n[deps]\nquic = { lib = "quic" }\n' >"$tmp/win/gyr.toml"
cat >"$tmp/win/src/main.gyr" <<'GYR'
use quic
use os.socket

fn main() {
    var c = quic.connect(socket.localhost(443), "localhost").unwrap()
    _ = quic.poll(&mut c)
    quic.close(c)
}
GYR
"$gyr" size --host windows-x86_64 "$tmp/win" >out
awk '/^Section contains the following imports:/ { on = 1; next }
     on && /^  [^ ].*\.dll$/ { dll = $1; next }
     on && /^      \[/ { print dll, $NF }' out >imports
grep -iq 'ws2_32.dll .*sendto' imports
if grep -Eiq 'lib(crypto|ssl)|OSSL_|SSL_' imports; then exit 1; fi
"$gyr" lib info mqtt >out
grep -q 'examples/mqtt_client' out
"$gyr" doc --all -o all.html
grep -Fq 'data-module="std.stream"' all.html
grep -Fq 'data-module="postgres"' all.html
grep -Eq 'class="ref" href="#f[0-9]+-[0-9]+">Stream</a>' all.html
grep -q 'Tier 3+' all.html
"$gyr" doc --test "$root/lib/search" --json >out
grep -q '"passed":1,"failed":0' out
cat >src/main.gyr <<'GYR'
// ```gyr,run
// assert(false)
// ```
pub fn old(x: u8) -> u8 { x }
GYR
if "$gyr" doc --test --json >out 2>err; then exit 1; fi
grep -q '"failed":1' out
printf '// Record.\npub struct Record { pub missing: u8, hidden: u8 }\n' >src/main.gyr
if "$gyr" doc --check >out; then exit 1; fi
grep -q 'Record.missing' out
if grep -q 'Record.hidden' out; then exit 1; fi
printf 'pub fn old(x: u8) -> u8 { x }\n' >src/main.gyr
if "$gyr" doc --check --json >out; then exit 1; fi
grep -q '"name":"old"' out
"$gyr" api snapshot -o old.json
mkdir benches
printf '#[bench]\nfn sample() {}\n' >benches/run.gyr
# Keep the temporary repository independent of global signing settings and hooks.
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
git init -q
mkdir -p lib/probe/src lib/probe/tests
printf '[package]\nname = "probe"\ntier = 3\n' >lib/probe/gyr.toml
printf 'pub fn number() -> u8 { 1 }\n' >lib/probe/src/probe.gyr
printf '[project]\nname = "probe_tests"\n[deps]\nprobe = { path = ".." }\n' >lib/probe/tests/gyr.toml
printf 'use probe\n#[test]\nfn works() { assert(probe.number() == 1) }\n' >lib/probe/tests/check.gyr
git add gyr.toml src benches lib
git -c user.email=gyr@example.org -c user.name=gyr commit -qm first
printf '// Identity.\npub fn old(x: u16) -> u16 { x }\n// An addition.\npub fn extra() {}\n' >src/main.gyr
"$gyr" doc --check
"$gyr" doc --json >new.json
"$gyr" api diff old.json old.json --json >out
grep -Fq '"changes":[]' out
if "$gyr" api diff old.json new.json --json >out; then exit 1; fi
grep -q '"change":"changed"' out
grep -q '"change":"added"' out
grep -q '"breaking":1' out
git add src
git -c user.email=gyr@example.org -c user.name=gyr commit -qm second
if "$gyr" api diff HEAD~1 HEAD >out; then exit 1; fi
grep -q 'changed old' out
GYR_BENCH_FAKE=1000,1000,1000,2000,2000,2000 "$gyr" bench --compare HEAD --runs 3 --json >out
grep -q '"image_bytes_delta":0' out
grep -Eq '"last_ns":[1-9].*"delta_ns":[1-9]' out
if GYR_BENCH_FAKE=1000,1000,1000,1000,1000,2000,2000,2000,2000,2000 \
    "$gyr" bench --compare HEAD --runs 5 --check-regression 10 --json >out 2>err; then exit 1; fi
grep -q '"why":"regression"' out
test ! -e .gyr/bench/last.txt
# An accidental selector argument of "0" disables bench/search's workload.
printf 'use os.env\nfn main() { assert(env.count() == 1) }\n' >whole.gyr
GYR_BENCH_FAKE=1000 "$gyr" bench --host native --runs 1 whole.gyr >out
GYR_LIB="$tmp/app/lib" "$gyr" size --lib probe --compare HEAD --json >out
grep -q '"image_delta":0' out
# The tier 3 probe runs natively. WASI options apply only to the Wasm
# target, which is listed under its canonical name even when skipped.
GYR_LIB="$tmp/app/lib" "$gyr" lib matrix probe --targets native,wasm32-wasip1 \
    --no-simd --wasi-env MODE=test --json >out
grep -q '"status":"passed"' out
grep -q '"target":"wasm32-wasi","status":"incompatible"' out
printf 'pub fn number() -> u8 { 2 }\n' >lib/probe/src/probe.gyr
if GYR_LIB="$tmp/app/lib" "$gyr" lib matrix probe --targets native --json >out; then exit 1; fi
grep -q '"failed":1' out
if "$gyr" api diff nonexistent-ref HEAD 2>err; then exit 1; fi
echo 'library tooling: ok'
