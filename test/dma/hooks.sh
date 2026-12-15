#!/bin/sh
# The cache hooks (docs/dma.md §5): on both parts dma_handoff and
# dma_return do nothing and cost nothing (uart_tx.expected: no function of
# theirs in the image). Here a copy of the standard library whose
# manifest for PART records each call — which hook, the buffer's address
# and length, whether the DMA writes it, and channels 0 and 1's state then — and
# a program under gyr test that checks them: for a transfer to UART0 on
# channel 0 and a memory copy on channel 1, every buffer handed off before its channel starts
# (no channel busy, none's interrupt armed) and returned after it has
# finished (not busy, no transfers left), with the address and length the
# buffer has, handoffs before returns.
#
#   test/dma/hooks.sh GYR ROOT PART

set -u
gyr=$1
root=$(cd "$2" && pwd)
part=${3:-rp2350}
case $gyr in /* | [A-Za-z]:/*) ;; *) gyr=$PWD/$gyr ;; esac
tmp=$(mktemp -d "${TMPDIR:-/tmp}/dmahooks.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
tmp=$(cd "$tmp" && pwd -P)
cp -R "$root/std" "$tmp/std"
mkdir "$tmp/prog"
m=$tmp/std/hal/devices/$part/manifest.gyr
grep -q '^pub fn dma_handoff(addr: u32, len: u32, writes: bool) {}$' "$m" &&
	grep -q '^pub fn dma_return(addr: u32, len: u32, writes: bool) {}$' "$m" || {
	echo "hooks.sh: $part's manifest has no empty dma_handoff and dma_return"
	exit 1
}
sed -e '/^pub fn dma_handoff(addr: u32, len: u32, writes: bool) {}$/d' \
	-e '/^pub fn dma_return(addr: u32, len: u32, writes: bool) {}$/d' "$m" >"$tmp/m.gyr"
cat >>"$tmp/m.gyr" <<'EOS'

// The test's hooks (test/dma/hooks.sh): each call recorded.
pub static var HOOKS: [u32; 16] = [0; 16]
pub static var NHOOKS: u32 = 0

fn record(k: u32, addr: u32, len: u32, writes: bool) {
    if NHOOKS < 4 {
        let i = NHOOKS * 4
        HOOKS[i] = k
        HOOKS[i + 1] = addr
        HOOKS[i + 2] = len
        var f: u32 = if writes { 1 } else { 0 }
        if (DMA_INTE0 as u32 & 3) != 0 { f |= 2 }
        if dma_busy<0>() || dma_busy<1>() { f |= 4 }
        HOOKS[i + 3] = f | (dma_left<0>() + dma_left<1>()) << 8
        NHOOKS += 1
    }
}

pub fn dma_handoff(addr: u32, len: u32, writes: bool) { record(1, addr, len, writes) }

pub fn dma_return(addr: u32, len: u32, writes: bool) { record(2, addr, len, writes) }
EOS
cp "$tmp/m.gyr" "$m"
cat >"$tmp/prog/hooks.gyr" <<'EOS'
use hal.{dma, uart}
use hal.dma.mem

static var MSG: [u8; 4] = [1, 2, 3, 4]
static var A: [u32; 8] = [1, 2, 3, 4, 5, 6, 7, 8]
static var B: [u32; 8] = [0; 8]

#[test]
fn transfer() {
    var tx = uart.tx(GPIO0, baud = 115200)
    let msg = dma.buffer(&mut MSG)
    let a = msg.addr()
    let t = dma.channel(DMA0).start(msg, tx.tx_dma())
    let (msg, ch) = t.done().block()
    assert(NHOOKS == 2)
    assert(HOOKS[0] == 1 && HOOKS[1] == a && HOOKS[2] == 4 && HOOKS[3] & 7 == 0)
    assert(HOOKS[4] == 2 && HOOKS[5] == a && HOOKS[6] == 4 && HOOKS[7] == 0)
    msg.leak()
    ch.leak()
    tx.leak()
}

#[test]
fn copy() {
    let src = dma.buffer32(&mut A)
    let dst = dma.buffer32(&mut B)
    let sa = src.addr()
    let da = dst.addr()
    let (src, dst, ch) = mem.copy(dma.channel(DMA1), src, dst).done().block()
    assert(dst.get(7) == 8 && NHOOKS == 4)
    assert(HOOKS[0] == 1 && HOOKS[1] == sa && HOOKS[2] == 32 && HOOKS[3] & 7 == 0)
    assert(HOOKS[4] == 1 && HOOKS[5] == da && HOOKS[6] == 32 && HOOKS[7] & 7 == 1)
    assert(HOOKS[8] == 2 && HOOKS[9] == sa && HOOKS[10] == 32 && HOOKS[11] == 0)
    assert(HOOKS[12] == 2 && HOOKS[13] == da && HOOKS[14] == 32 && HOOKS[15] == 1)
    src.leak()
    dst.leak()
    ch.leak()
}
EOS
out=$("$gyr" test "$tmp/prog/hooks.gyr" --std "$tmp/std" --target "$part" 2>&1)
rc=$?
printf '%s\n' "$out" | sed "s|$tmp/||"
[ $rc -eq 0 ] && printf '%s\n' "$out" | grep -q '^result    2 passed, 0 failed$'
