// mote: stack --std ../../../std --target esp32c3
// #[isr] on the ESP32-C3 (docs/rv32.md §4.1, docs/manifest.md §24.3): the
// startup routes the bound source SYSTIMER_TARGET0 to CPU line 1 through
// IRQ_MATRIX, mtvec is vectored with its table at the 256-byte aligned
// trap entry, and mote stack adds the trap entry's frame to the handler's.
use hal.gpio

#[isr(SYSTIMER_TARGET0)]
fn alarm() {
    SYSTIMER_INT_CLR = 1
}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
    }
}
