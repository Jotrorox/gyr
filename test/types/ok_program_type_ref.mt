// mote: check
// A function that takes a running program's handle by reference and
// awaits room in its FIFO (docs/program.md §4).
use hal.device.Pin

program out8 {
    out bus: 1 pin
    in tx: u8
    loop {
        bus = tx.next(1)
    }
}

const BUS: Pin = Pin { port: 0, bit: 4 }

async fn send(p: &Program<out8, Running>, v: u8) {
    await p.tx.push(v)
}

async fn main() {
    let p = out8.load(bus = BUS).start()
    await send(&p, 0x5A)
}
