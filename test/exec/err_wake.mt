// mote: check --target attiny85
// power.sleep's wake_on is checked against the manifest's SLEEP
// (docs/exec.md §6, docs/manifest.md §10): doc.pdf, "Edge and level facts
// come from the manifest and are checked", and "one wrong edge/level fact
// becomes a button that never wakes the part". Timer0 stops in power-down,
// so its overflow cannot wake the part from it; a pin change and the
// watchdog can, and in idle every interrupt can.
use hal.{power}

static t: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() { t.store(1) }

fn main() -> never {
    power.sleep(Mode.Idle, wake_on = [TIMER0_OVF, PCINT0])
    power.sleep(Mode.PowerDown, wake_on = [PCINT0, WDT, INT0, USI_START])
    power.sleep(Mode.AdcNoise, wake_on = [ADC, EE_RDY])
    loop {
        // error@+1: TIMER0_OVF does not wake the attiny85 from Mode.PowerDown, which only INT0, PCINT0, WDT and USI_START wake; sleep in Mode.Idle
        power.sleep(Mode.PowerDown, wake_on = [PCINT0, TIMER0_OVF])
    }
}
