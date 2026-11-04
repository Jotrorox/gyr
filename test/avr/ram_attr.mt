// mote: build --target attiny85 -o /dev/null
// doc.pdf's #[ram] places a function in SRAM, "so the budget is exact even
// on an XIP part". An AVR core executes only from flash, and its cycle
// counts are exact there already, so on the ATtiny85 the attribute has
// no effect: a warning at it (docs/avr.md §1), and the image is made.
static ticks: Atomic<u16> = Atomic.new(0)

#[isr(TIMER0_OVF, budget = 40.cycles())]
#[ram]
fn tick() { ticks.add(1) }

fn main() -> never {
    loop {}
}
