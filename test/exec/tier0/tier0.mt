// mote: size --target attiny85 --strict-timing
// doc.pdf, "Example programs", Tier 0, verbatim below the comments: a
// debounced button toggles an LED and the part sleeps between presses.
// doc.pdf expects ~90 bytes of flash, 1 byte of RAM and 4 bytes of stack;
// the image is 92 bytes, 1 byte of RAM and 3 of stack (docs/exec.md §8
// says where they go: the vector table ends at PCINT0, docs/avr.md §4).
// The PCINT0 handler meets its budget of 12 cycles (11).
use hal.{gpio, pcint, power, timer}

static changed: Atomic<bool> = Atomic.new(false)

#[isr(PCINT0, budget = 12.cycles())]
fn on_change() { changed.store(true) }          // PCINT on the ATtiny85 fires on any change; no edge select

fn main() -> never {
    let led = gpio.pin(PB0).output()
    let btn = gpio.pin(PB2).input(pullup)
    pcint.enable(btn)                            // `edge = falling` would be a compile error on this part
    loop {
        power.sleep(Mode.PowerDown, wake_on = [PCINT0])
        if changed.swap(false) {
            timer.delay(20.ms())                 // debounce
            if btn.is_low() { led.toggle() }     // the software edge filter: act only on the pressed level
        }
    }
}
