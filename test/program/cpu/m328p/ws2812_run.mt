// mote: size
// The WS2812 body on PB0 of the ATmega328P (docs/program.md §17.8): two
// words pushed 80 us apart. mote size shows the engine's cost: the Image
// with its routine, the runtime and the state; test/program/cpu/compare.sh
// runs it and compares its PB0 timeline with the PIO's on the RP2040.
program ws2812 {
    clock 8.mhz()                       // one cycle = 125 ns; one bit = 10 cycles = 1.25 µs
    out data: 1 pin                     // one output pin, driven by the program
    in  tx: u32 shift left 24           // word stream from the CPU, 24 bits used
    loop {                              // every statement costs one cycle, `wait N` costs N
        let b = tx.next()               // 1   line low; stalls low when the FIFO is empty, which is the WS2812 reset
        data = 1                        // 1   high
        wait 2                          // 3   high so far: T0H = 375 ns
        data = b                        // 1   stays high for a 1-bit, falls for a 0-bit
        wait 3                          //     1-bit: high for 7 cycles = 875 ns (T1H)
        data = 0                        // 1
        wait 1                          //     0-bit low 7 cycles = 875 ns (T0L); 1-bit low 3 = 375 ns (T1L)
    }                                   // both bit values take exactly 10 cycles: no branch, nothing to balance
}

fn main() -> never {
    let strip = ws2812.load(data = PB0).start()
    strip.tx.push(0xa5c30f00).block()
    80.us().spin()
    strip.tx.push(0x5a3c9600).block()
    loop {}
}
