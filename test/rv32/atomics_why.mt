// mote: size --why bump --target rv32noa
// mote size --why on a part without the A extension (docs/rv32.md §6.5):
// after the chain that keeps bump alive, a line names its Atomic<T>
// read-modify-writes, which run with interrupts masked (RISCV.atomics =
// "masked"); the plain load in main is not one.
static ticks: Atomic<u32> = Atomic.new(0)
static flags: Atomic<u8> = Atomic.new(0)

fn bump(n: u32) {
    ticks.add(n)
    flags.or(1)
}

fn main() -> never {
    loop {
        bump(2)
        if ticks.load() > 100 { bump(1) }
    }
}
