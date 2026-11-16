// mote: size --sim
// The buffer formatter on an 8-bit Tier 1 part (docs/fmt.md §9.4): the
// concept's JSON line, a negative fixed-point number, 64 bits and a
// buffer too small, formatted on the ATmega328P and sent out of its
// USART. avr.run.sim compares the bytes.
use fmt
use hal.usart

fn main() {
    var tx = usart.tx(PD1, baud = 38400)
    var line: [u8; 40] = [0; 40]
    let seq: u16 = 1234
    let temp: q<8, 8> = 21.5
    let cold: q<8, 8> = -10.25
    let big: u64 = 18446744073709551615
    var n: usize = 0
    match fmt.write(&mut line, "{{\"seq\": {}, \"c\": {}}}\n", seq, temp) {
        Ok(k) => { n = k }
        Err(_) => {}
    }
    for b in &line[0..n] { tx.write(b).block() }
    n = fmt.write(&mut line, "{} {} {}\n", cold, big, n > 0).unwrap_or(0)
    for b in &line[0..n] { tx.write(b).block() }
    // 44 bytes into 40: the first 40, and the length it would have had
    match fmt.write(&mut line, "{}{}{}{}", "0123456789", "0123456789", "0123456789", "01234567890123") {
        Ok(_) => {}
        Err(full) => {
            for b in &line[30..40] { tx.write(b).block() }
            n = fmt.write(&mut line, " full, {} needed\n", full.needed).unwrap_or(0)
            for b in &line[0..n] { tx.write(b).block() }
        }
    }
    2.ms().spin()   // the last two bytes are still in the USART
    tx.leak()
}
