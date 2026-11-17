// mote: build --target rv32full --sim --asm
// Atomic<T> on a part with the A extension (docs/rv32.md §6.5): a word's
// add, sub, or, and and swap are one AMO each (amoadd.w of the negated
// operand for sub; swap's old value is its result); a byte's and a halfword's run an lr.w/sc.w loop on the
// word that holds them under the field's mask; an 8-byte atomic, as on
// every part, runs with interrupts masked (csrrci t3, mstatus ; …; csrrs:
// t3, as gp holds the statics' base, docs/rv32.md §5).
// atomics_noa.mt is the same program on the part without A, every
// read-modify-write masked. atomics.run.sim checks the values.
static w: Atomic<u32> = Atomic.new(10)
static h: Atomic<u16> = Atomic.new(0x1234)
static b: Atomic<u8> = Atomic.new(7)
static d: Atomic<u64> = Atomic.new(5)
static var got: u32 = 0
static var ok: u8 = 0

fn main() {
    w.add(5)
    w.sub(3)
    w.add(1)
    got = w.swap(100)               // 13
    w.or(0x100)
    w.and(0x1F0)                    // 0x160
    h.add(0x0101)                   // 0x1335
    h.or(0x8000)                    // 0x9335
    b.sub(2)                        // 5
    got = got + b.swap(9) as u32    // 18
    d.add(7)                        // 12
    if got == 18 && w.load() == 0x160 && h.load() == 0x9335 && b.load() == 9 && d.load() == 12 {
        ok = 1
    }
}
