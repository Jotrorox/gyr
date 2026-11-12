// mote: build --asm --sim
// .ramtext on the RP2040 (docs/thumb.md §15): the #[ram] functions and the
// runtime parts they call, in SRAM after .bss, their bytes in flash after
// the .data image. The startup copies .data (six words: a loop) and then
// .ramtext with the same pointer, before anything else runs. A call from
// flash to SRAM (main to `tick_twice`) and back (`tick_twice` to `slow`)
// is a far call, ip loaded through r0; the vector table holds the SRAM
// address of the #[ram] ISR `alarm`, and a check in SRAM code calls the
// copy of its trap stub in SRAM, which jumps on to __trap in flash.
// layout_rp2350.mt is the same program on the RP2350; layout.run.sim and
// layout_rp2350.run.sim run them.
static ticks: Atomic<u32> = Atomic.new(0)
static var seeds: [u32; 6] = [1, 2, 3, 4, 5, 6]
static var out: u32 = 0

#[isr(TIMER_IRQ_0)]
#[ram]
fn alarm() { ticks.add(1) }

fn slow(a: u32) -> u32 { a *% 3 }

#[ram]
fn tick_twice(i: u32) -> u32 { slow(seeds[i]) +% seeds[i] }

fn main() {
    out = tick_twice(out as usize as u32 % 6)
}
