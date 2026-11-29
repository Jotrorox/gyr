// A counter on a port: PB0..PB4 show a 5-bit count that steps every
// 100 ms. bench/c/counter.c is the same in C.
use hal.timer

fn main() -> never {
    DDRB = 0x1F
    var n: u8 = 0
    loop {
        PORTB = n & 0x1F
        n = n +% 1
        timer.delay(100.ms())
    }
}
