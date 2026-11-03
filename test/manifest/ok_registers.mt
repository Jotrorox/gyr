// mote: check --std ../../std --target attiny85
// What register code may do: read and write fields, write whole
// registers with numbers, read-modify-write fields that are plain rw
// (also in registers that hold flags), clear a flag by writing 1 to it,
// toggle a pin through PINB, and use a register's value as a number.
use hal.devices.attiny85.{DDRB, GIMSK, MCUCR, PCMSK, PINB, PORTB, TCCR0A, TCCR0B, TCNT0, TIFR, TIMSK, USICR, USISR, WDTCR}

#[isr(TIMER0_OVF)]
fn tick() {
    TIFR.tov0 = 1
}

#[isr(PCINT0)]
fn changed() {}

fn setup() {
    DDRB.ddb0 = 1
    DDRB = 0x3F
    PORTB = 0x00
    PORTB.pb0 = 1
    PORTB.pb1 ^= 1
    PORTB |= 0x04
    PORTB = PORTB & 0x3E
    TCCR0A = 0
    TCCR0B.cs0 = 0b101
    TCNT0 = 0
    TIMSK.toie0 = 1
    TIFR = 0x02
    MCUCR.sm = 2
    MCUCR.se = 1
    GIMSK.pcie = 1
    PCMSK.pcint2 = 1
    WDTCR.wdie = 1
    USISR.usicnt = 0
    USICR.usiwm = 2
    USICR.usitc = 1
    PINB.pinb0 = 1
}

fn level() -> u8 {
    let raw = PINB as u8
    if PINB.pinb2 == 0 { return 0 }
    let t: u8 = TCNT0 +% 1
    let flags: u8 = TIFR.tov0 | USISR.usioif
    raw & t & flags
}
