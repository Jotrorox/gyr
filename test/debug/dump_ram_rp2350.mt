// mote: debug --dump --target rp2350
// The ELF file of a program with code in SRAM (docs/debug.md §4,
// docs/thumb.md §15): the #[ram] functions and the trap stub copy their
// check calls are in a section .ramtext whose program header loads it at
// its image in flash (LMA, after .data's) and runs it in SRAM (VMA, after
// .bss); their symbols, line rows and frames are at their run addresses,
// the unit's ranges list the flash and the SRAM pieces apart, and the far
// call into SRAM (push {r0}, ..., blx ip) leaves the caller's frame as it
// was. dump_ram_rp2040.mt is the same program on the RP2040.
use hal.timer

static ticks: Atomic<u32> = Atomic.new(0)
static var seeds: [u32; 6] = [1, 2, 3, 4, 5, 6]
static var out: u32 = 0

#[isr(TIMER_IRQ_0)]
#[ram]
fn alarm() { ticks.add(1) }

fn slow(a: u32) -> u32 { a *% 3 }

#[ram]
fn tick_twice(i: u32) -> u32 {
    let a = slow(seeds[i])
    a +% seeds[i]
}

fn main() -> never {
    loop {
        out = tick_twice(out % 6)
        timer.delay(1.ms())
    }
}
