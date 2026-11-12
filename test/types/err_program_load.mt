// mote: check
// load() needs every pin group of the header, by name.
use hal.device.Pin

program spi {
    out sck: 1 pin
    out mosi: 1 pin
    loop {
        sck = 1
        sck = 0
    }
}

fn start(p: Pin) {
    let h = spi.load(sck = p) // error@+0: load needs pin group 'mosi' of program 'spi'
}
