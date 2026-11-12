// mote: timing
// mote timing for the WS2812 program of ws2812_run.mt: every part's
// cycles, then the cpu engine's contract, counted again with the Cortex-M33's
// decoder and cycle table (docs/program.md §17.3, docs/stack.md §11)
// on the RP2350 at 150 MHz, the routine run from SRAM.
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
