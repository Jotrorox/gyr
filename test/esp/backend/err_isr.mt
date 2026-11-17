// mote: build --std ../../../std --target esp32c3 -o /dev/null
// #[isr] on a part whose RISCV.irqc is "c3" (docs/manifest.md §24.9,
// docs/rv32.md §4): the RV32 backend does not route the interrupt matrix
// yet, so the binding is refused by name (the full and micro executors'
// tick on SYSTIMER_TARGET0 is refused the same way).
use hal.gpio

#[isr(SYSTIMER_TARGET0)]
// error@+1: #[isr(SYSTIMER_TARGET0)]: the RV32 backend serves interrupts on an "xh3irq" controller only; the esp32c3's RISCV.irqc is "c3", whose interrupts it does not route yet
fn alarm() {}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
    }
}
