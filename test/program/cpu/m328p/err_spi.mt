// mote: check
// test/program/spi.mt's body at its 4 MHz: 4 core cycles a program cycle,
// and the cpu engine needs 6 from the write of mosi to the write of sck
// (docs/program.md §17.3). spi.mt beside this one runs it at 1 MHz.
program spi {
    clock 4.mhz()
    out sck: 1 pin
    out mosi: 1 pin
    in miso: 1 pin
    in tx: u8 shift left 8
    out rx: u8 shift left 8
    loop {
        loop 8 {
            mosi = tx.next()
            sck = 1 // error@+0: too slow for the cpu engine at 16000000 Hz: the pin write comes 1 program cycle (4 cycles) after the pin write, and the cpu engine's code between them takes 6 cycles
            rx.push(miso)
            sck = 0
        }
    }
}
