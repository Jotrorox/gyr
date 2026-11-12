// mote: check --programs --target rp2040
// The concept's WS2812 body, verbatim (doc.pdf, "Programmable state
// machines"): 10 cycles a bit at 8 MHz, T0H 3 cycles = 375 ns, T1H 7 = 875 ns.
//
// On the PIO engine (docs/program.md §11, §13) it is four words, worked
// out by hand from the RP2040 datasheet §3.4 (bits 15:13 the instruction,
// 12:8 the delay, no side-set: data is the group the body writes b to, so
// its 1 and 0 are MOV PINS, ~NULL and MOV PINS, NULL; each wait is the
// delay of the write before it):
//
//   let b = tx.next()    out x, 1             011 00000 001 00001    = 0x6021  1 cycle
//   data = 1; wait 2     mov pins, ~null [2]  101 00010 000 01 011   = 0xa20b  3
//   data = b; wait 3     mov pins, x [3]      101 00011 000 00 001   = 0xa301  4
//   data = 0; wait 1     mov pins, null [1]   101 00001 000 00 011   = 0xa103  2
//
// 10 cycles, wrap 3 -> 0; CLKDIV 15 + 160/256 (8 MHz from 125 MHz);
// autopull at 24, shifting left. test/program/pio/ws2812_load.mt loads it
// and test/sim/pio/timing.sh measures 375 / 875 ns highs.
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
