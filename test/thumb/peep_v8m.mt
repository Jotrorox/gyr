// mote: build --sim --asm --target rp2350
// The clean-up after selection on ARMv8-M Main (docs/thumb.md §6.13,
// §6.2): bump stays a call and changes r0 and r3 only, so main keeps
// TIMER0's base in r1 across both calls (what a call of a function of
// the program changes is what that function's code writes); the wire
// struct's u16 at offset 1 and u32 at offset 3 are one ldrh.w and one
// ldr.w each (Normal memory takes unaligned halfwords and words, with a
// cycle more that mote timing allows: main is data-dependent), not byte
// by byte; pkt's address is `out`'s less 8 (sub.w from a register that
// holds one, its literal's only load), and the clock's start-up derives
// its bases the same way (add.w, sub.w). peep_v8m.run.sim checks the
// values and the cycles (--profile).
struct Pkt wire { tag: u8, len: u16, crc: u32, flags: u8 }

static var pkt: Pkt = Pkt { tag: 1, len: 0x1234, crc: 0x89ABCDEF, flags: 2 }
static var out: [u32; 4] = [0, 0, 0, 0]

fn bump() {
    TIMER0_ALARM3 = TIMER0_ALARM3 +% 1
    TIMER0_ALARM2 = TIMER0_ALARM2 +% 3
}

fn main() {
    RESETS_RESET.timer0 = 0
    while RESETS_RESET_DONE.timer0 == 0 {}
    TIMER0_ALARM0 = 5
    bump()
    TIMER0_ALARM1 = 6
    bump()
    out[0] = TIMER0_ALARM0 +% TIMER0_ALARM1
    out[1] = TIMER0_ALARM2 +% TIMER0_ALARM3
    out[2] = pkt.len as u32 +% pkt.flags as u32
    out[3] = pkt.crc
}
