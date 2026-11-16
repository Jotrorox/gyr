// mote: build --sim --asm
// test/thumb/sel/frame.mt for the RV32 backend (docs/rv32.md §6, §13), on this
// directory's test part (mote.toml); frame.run.sim expects every check to pass.
// What it exercises, as written for the Thumb backend:
// Large frames and the rest of the atomics (docs/thumb.md §5, §6.5): a
// function with 2 KB of slots moves SP by a literal through r4, reaches
// its slots and its stacked parameters through literals added to SP (the
// pushed bytes added to the latter once the prologue is known), and keeps
// values across calls in r4..r7 and spilled; atomics of 8 bytes, swap and
// sub run with PRIMASK saved, interrupts off and restored, and cli/sei are
// cpsid/cpsie. frame.run.sim expects every check to pass.
use hal.cpu

static var seed: u32 = 5
static count: Atomic<u64> = Atomic.new(10)
static flag: Atomic<u16> = Atomic.new(7)

static var checks: u8 = 0
static var fails: u8 = 0

fn check(ok: bool) {
    checks = checks +% 1
    if !ok { fails = fails +% 1 }
}

fn id(x: u32) -> u32 { x }

fn big(a: u32, b: u32, c: u32, d: u32, e: u32, f: u32) -> u32 {
    var t: [u32; 520] = [0; 520]
    t[a] = e
    t[519] = f
    let p = id(a) +% id(b) +% id(c) +% id(d)
    let q = id(e) *% 2 +% id(f) *% 3 +% p
    t[a] +% t[519] +% q +% p +% e +% f
}

fn atoms() -> u64 {
    cpu.cli()
    count.add(5)
    count.sub(2)
    let old = flag.swap(9)
    flag.sub(1)
    cpu.sei()
    count.load() +% old as u64 +% flag.load() as u64
}

fn main() {
    let s = seed
    check(big(s, s +% 1, s +% 2, s +% 3, s *% 8, s *% 10) == 40 + 50 + (80 + 150 + 26) + 26 + 40 + 50)
    check(atoms() == 13 + 7 + 8)
}
