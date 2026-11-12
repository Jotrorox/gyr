// mote: size --strict-timing
// test/exec/tier0 (doc.pdf's Tier 0 example) on the RP2040 (docs/exec.md
// §13): a debounced button toggles an LED and the core sleeps in WFI
// between presses. Bank 0 latches each edge in INTR, which its handler
// clears (write-1-to-clear) where the AVR's pin change flag clears itself;
// the handler is #[ram], so with --strict-timing its cycles are exact, and
// it meets its budget (docs/stack.md §10.2).
use hal.{gpio, pcint, power, timer}

static changed: Atomic<bool> = Atomic.new(false)

#[isr(IO_IRQ_BANK0, budget = 30.cycles())]
#[ram]
fn on_change() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    changed.store(true)
}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn)
    loop {
        power.sleep(Mode.Idle, wake_on = [IO_IRQ_BANK0])
        if changed.swap(false) {
            timer.delay(20.ms())
            if btn.is_low() { led.toggle() }
        }
    }
}
