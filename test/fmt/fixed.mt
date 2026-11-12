// mote: sim --until 40ms
// A q<I,F> as a log argument (docs/fmt.md §3): the record carries its raw
// bits, as the integer of its width, and the table its type as qI.F; the
// decoder prints raw / 2^F with the decimals that tell two steps apart
// (q<8,8>: three), and {:x} the raw bits.
use fmt
use hal.uart

fn main() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))
    let t: q<8, 8> = 21.5
    let cold: q<8, 8> = -10.25
    let small: q<1, 7> = -0.5
    let fine: q<4, 12> = 3.14159
    let wide: q<16, 16> = -1234.5
    log.info("t {} C, cold {} C ({:x})", t, cold, cold)
    log.info("small {}, fine {}, wide {}", small, fine, wide)
    loop {}
}
