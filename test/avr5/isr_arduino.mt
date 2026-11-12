// mote: build --asm --programmer arduino
// Behind a bootloader that starts the program with SP below RAMEND (the
// "arduino" programmer: the Uno's optiboot leaves SP at RAMEND - 2,
// docs/hw.md §9), the startup sets SP whenever the stack is used, though
// SP0 is RAMEND here (no reserved bytes kept, no frame of main): one
// `ldi ; out SPL`, SPH being RAMEND's already (docs/avr.md §3).
use hal.devices.big5.TIMSK0

static TICKS: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() { TICKS.add(1) }

fn main() -> never {
    TIMSK0.toie0 = 1
    loop {}
}
