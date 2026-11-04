// mote: check --target attiny85
// The ADC wakes the ATtiny85 from idle and ADC noise reduction, not from
// power-down (datasheet 7.1, the manifest's SLEEP): the error names the
// modes it wakes the part from.
use hal.{power}

fn main() -> never {
    loop {
        // error@+1: ADC does not wake the attiny85 from Mode.PowerDown, which only INT0, PCINT0, WDT and USI_START wake; sleep in Mode.Idle or Mode.AdcNoise
        power.sleep(Mode.PowerDown, wake_on = [ADC])
    }
}
