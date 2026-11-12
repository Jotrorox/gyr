// mote: size
// test/exec/trap/hook on the RP2040 (docs/exec.md §6, docs/thumb.md §7):
// the overflow traps, the #[trap] hook records the reason in SEEN (1,
// Overflow) and drives GPIO15 high, then the handler resets through
// AIRCR, at once (the AVR's watchdog waits 16 ms).
use hal.{gpio, power}
use hal.power.Trap

static SEEN: Atomic<u8> = Atomic.new(0)
static START: u8 = 0

#[trap]
fn on_trap(t: Trap) {
    SEEN.store(t.reason() as u8)
    SIO_GPIO_OE_SET = 1 << 15
    SIO_GPIO_OUT_SET = 1 << 15
}

fn main() -> never {
    gpio.banks_on()
    gpio.function(15, 5)
    var x = START
    loop {
        x = x + 50
    }
}
