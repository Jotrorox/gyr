// mote: build --target rv32noa --sim --asm
// atomics.mt on the part without the A extension (docs/rv32.md §6.5,
// RISCV.atomics = "masked"): every read-modify-write of an Atomic<T>, a
// word's too, runs between csrrci t3, mstatus, 8 and csrrs zero, mstatus,
// t3 (gp holds the statics' base, docs/rv32.md §5), as the concept
// specifies for single-core parts; plain loads and stores of up to a word
// stay plain. atomics_noa.run.sim checks the values.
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
