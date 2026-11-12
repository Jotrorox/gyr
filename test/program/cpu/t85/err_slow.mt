// mote: check
// The WS2812 body on an ATtiny85 at 8 MHz: one core cycle a program
// cycle, and the cpu engine needs 5 between data = 1 and data = b (the
// store, then the toggle that depends on the bit), where the body gives
// 3: wait 2 cannot be met (docs/program.md §17.3).
program ws2812 {
    clock 8.mhz()                       // one cycle = 125 ns; one bit = 10 cycles = 1.25 µs
    out data: 1 pin                     // one output pin, driven by the program
    in  tx: u32 shift left 24           // word stream from the CPU, 24 bits used
    loop {                              // every statement costs one cycle, `wait N` costs N
        let b = tx.next()               // 1   line low; stalls low when the FIFO is empty, which is the WS2812 reset
        data = 1                        // 1   high
        wait 2                          // error@+0: too slow for the cpu engine at 8000000 Hz: wait 2 cannot be met: the pin write after it comes 3 program cycles (3 cycles) after the pin write before it, and the cpu engine's code between them takes 5 cycles
        data = b                        // 1   stays high for a 1-bit, falls for a 0-bit
        wait 3                          //     1-bit: high for 7 cycles = 875 ns (T1H)
        data = 0                        // 1
        wait 1                          //     0-bit low 7 cycles = 875 ns (T0L); 1-bit low 3 = 375 ns (T1L)
    }                                   // both bit values take exactly 10 cycles: no branch, nothing to balance
}

fn main() -> never {
    let strip = ws2812.load(data = PB0).start()
    loop {}
}
