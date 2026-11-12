// mote: size --target rp2040
// The concept's WS2812 body, verbatim, lowered by the PIO engine and
// loaded on GPIO16 (docs/program.md §15): two 24-bit words pushed 80 us
// apart, so the FIFO runs empty between them and the stalled `out` holds
// the line low. mote size lists the Image as the flash constant
// ws2812.image and the program's slots; test/sim/pio/timing.sh runs it
// and checks its VCD as it checks the hand-lowered words of
// test/sim/pio/ws2812.s: 375 / 875 ns highs, 1250 ns a bit.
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
    let strip = ws2812.load(data = GPIO16).start()
    strip.tx.push(0xa5c30f00).block()
    80.us().spin()
    strip.tx.push(0x5a3c9600).block()
    loop {}
}
