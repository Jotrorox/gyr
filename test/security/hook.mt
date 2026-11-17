// mote: sim --until 30ms
// The #[trap] hook after a guard hit (docs/security.md §6): __guard calls
// it with the trap word, on the core's whole stack, since the faulting
// stack is full: here the main stack overflowed (overflow_main.mt's lying
// recursion), and the hook, given MSP at the top again, records the
// reason, drives GPIO15 high and reboots into BOOTSEL, which stops the
// run before __guard's own reset. Its frames on the full stack would
// have been a second fault at priority -1: a lockup.
use hal.{gpio, power}
use hal.power.Trap

static SEEN: Atomic<u8> = Atomic.new(0)
static var depth: u32 = 0

#[trap]
fn on_trap(t: Trap) {
    SEEN.store(t.reason() as u8)
    SIO_GPIO_OE_SET = 1 << 15
    SIO_GPIO_OUT_SET = 1 << 15
    power.bootsel()
}

#[recursive(max_depth = 4)]
fn dive(k: u32) -> u32 {
    depth = k
    if k == 0 { 0 } else { dive(k - 1) +% 1 }
}

fn main() -> never {
    gpio.banks_on()
    gpio.function(15, 5)
    depth = dive(1_000_000)
    loop {}
}
