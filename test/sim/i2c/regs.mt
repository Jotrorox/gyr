// mote: size --sim
// The USI's registers as the simulator models them (docs/sim.md §8.7),
// written directly (run by regs.run.sim, which declares the bus and
// drives SDA): each check a bit of GPIOR2, the shifted bytes in GPIOR0
// and GPIOR1.
fn wait_until(m: u8) {
    while USISR & m == 0 {}
}

fn main() {
    var ok: u8 = 0
    // The software clock strobe (usics 0, usiclk): SDA (PB0, pulled up)
    // reads 1; two strobes shift it in twice and count the counter from
    // 14 over 15 to 0, which sets usioif and copies USIDR to USIBR.
    PORTB = 0x05
    USIDR = 0x81
    USISR = 0x0E
    USICR = 0x02
    USICR = 0x02
    if USIDR == 0x07 && USIBR == 0x07 && USISR == 0x40 && USICR == 0 {
        ok = ok | 0x01
    }
    // Two-wire mode (usiwm 2), the external clock on SCL's rising edge,
    // the counter on usitc. Both pins outputs at 1: released, high.
    USISR = 0xF0
    USIDR = 0xFF
    USICR = 0x2A
    DDRB = 0x05
    // The script pulls SDA low at 1 ms while SCL is high: a start. USIDC
    // says USIDR's bit 7 (1) is not what SDA reads; the start detector
    // holds SCL low while usisif is set.
    wait_until(0x80)
    if USISR & 0x10 != 0 && PINB & 0x04 == 0 {
        ok = ok | 0x02
    }
    USISR = 0x80                       // let SCL go
    1.us().spin()                      // PINB reads through its synchroniser
    if PINB & 0x04 != 0 {
        ok = ok | 0x04
    }
    // The script lets SDA go at 2 ms, SCL high: a stop.
    wait_until(0x20)
    ok = ok | 0x08
    // usitc toggles SCL and counts: four strobes, four edges; the shift
    // register takes SDA, which its bit 7 drives, at each rising edge:
    // 0xC0 shifts in a 1 (0x81), and another (0x03).
    USIDR = 0xC0
    USISR = 0x00
    USICR = 0x2B
    USICR = 0x2B
    USICR = 0x2B
    USICR = 0x2B
    if USISR & 0x0F == 4 && USIDR == 0x03 {
        ok = ok | 0x10
    }
    // Mode 3 (usiwm 3): an overflow holds SCL low until usioif is cleared.
    USICR = 0x3A
    USISR = 0x0F
    USICR = 0x3B                       // SCL falls, the counter overflows
    PORTB = PORTB | 0x04               // SCL let go, but held
    if PINB & 0x04 == 0 {
        ok = ok | 0x20
    }
    USISR = 0x40
    1.us().spin()
    if PINB & 0x04 != 0 {
        ok = ok | 0x40
    }
    // The external clock on SCL's falling edge (usics 3), the counter on
    // both edges (usiclk 0): two toggles by PORTB, two counts, one shift
    // of SDA, which bit 7 (1) drives while SCL is high: 0xC0 becomes 0x81,
    // whose bit 7 keeps SDA high (a 0 there would be a start).
    USIDR = 0xC0
    USICR = 0x2C
    USISR = 0xF0
    PORTB = PORTB & ~0x04
    PORTB = PORTB | 0x04
    GPIOR0 = USIDR
    GPIOR1 = USISR as u8
    GPIOR2 = ok
}
