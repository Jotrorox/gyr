// mote: check --target rp2350
// A pin group is its first pin and the pins after it (docs/program.md
// §14.1); each must be a pin of the part. The RP2350's manifest describes
// the Pico 2's RP2350A, whose QFN-60 has bank 0's GPIO0 to GPIO29, which
// the PIO blocks reach with GPIOBASE 0: a group that runs past GPIO29,
// or a pin from 30 on, is refused at load.
use hal.device.Pin

program bus {
    out d: 4 pins
    in tx: u32
    loop {
        d = tx.next(4)
    }
}

program one {
    out p: 1 pin
    in tx: u32
    loop {
        p = tx.next(1)
    }
}

const GPIO33: Pin = Pin { port: b'0', bit: 33 }

fn main() -> never {
    let h = bus.load(d = GPIO28).start() // error@+0: pin group 'd' of program 'bus' takes 4 pins from GPIO28, bits 28 to 31 of its port, and bit 30 is no pin of the rp2350 (its manifest's pins are GPIO0 to GPIO29)
    let k = one.load(p = GPIO33).start() // error@+0: bit 33 of port 0 is no pin of the rp2350 (its manifest's pins are GPIO0 to GPIO29): program 'one' cannot drive it
    loop {}
}
