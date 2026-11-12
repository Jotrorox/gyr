// mote: check
// The program the LSP sessions of test/lsp/ edit and hover over
// (docs/lsp.md §7): a pin claimed by a binding, a register, a reference
// to a local, and a call into the module led.
use hal.timer
use led

fn sum(buf: &[u8; 4]) -> u16 {
    var total: u16 = 0
    for b in buf {
        total = total + b as u16
    }
    total
}

fn main() -> never {
    let out = led.claim(PB1)
    let samples: [u8; 4] = [1, 2, 3, 4]
    let r = &samples
    let n = sum(r) + 1
    GPIOR0 = n as u8
    loop {
        led.flash(&out)
        timer.delay(500.ms())
    }
}
