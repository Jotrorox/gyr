// mote: check --programs
// test/program/spi.mt's body at 1 MHz: 16 core cycles a program cycle, an
// in and an out stream, each a word a pass of the forever loop and a bit a
// pass of the counted one (docs/program.md §17.3).
program spi {
    clock 1.mhz()
    out sck: 1 pin
    out mosi: 1 pin
    in miso: 1 pin
    in tx: u8 shift left 8
    out rx: u8 shift left 8
    loop {
        loop 8 {
            mosi = tx.next()
            sck = 1
            rx.push(miso)
            sck = 0
        }
    }
}
