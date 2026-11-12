// mote: check --programs --target rp2040
// SPI mode 0, most significant bit first: a bit goes out on MOSI while
// SCK is low, MISO is sampled after the rising edge. 4 cycles a bit and
// the loop's branch, 1 + 8 × 5 = 41 cycles a byte.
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
            sck = 1
            rx.push(miso)
            sck = 0
        }
    }
}
