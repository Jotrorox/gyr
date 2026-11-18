// mote: check
// The self-test that traps (docs/hw.md §15.2): a trap's way back, on
// purpose. Check 1 holds; the index of check 2 is out of bounds (7 and
// more: the TIMER's count cannot make it smaller), a Bounds trap, whose
// handler calls selftest's #[trap] hook, which sleeps; the watchdog check
// 1 armed brings the part back 8 + 1 s after the start: "stopped after
// check 1". Without the hook the trap's reset would find the armed boot
// vector and reboot into BOOTSEL at once.
use selftest

static var TABLE: [u8; 4] = [1, 2, 3, 4]

async fn main() {
    let c = selftest.start()
    await selftest.check(TABLE[0] == 1, 1)
    let i = (selftest.us(&c) / 1_000_000_000) as usize + 7
    await selftest.check(TABLE[i] == 0, 2)
    await selftest.pass(&c, 2.s())
}
