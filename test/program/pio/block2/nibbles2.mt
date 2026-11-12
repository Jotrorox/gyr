// mote: size
// test/program/pio/nibbles.mt's body on PIO2, the RP2350's third block
// ([program.nibbles] block = 2, docs/program.md §14.5): loaded, its words
// pushed and awaited from async fn main, so a full FIFO waits on
// PIO2_IRQ_0 (irq2), its flag raised and cleared through IRQ_FORCE and
// IRQ. cpu/compare.sh checks its sixteen values against block 0's run.
program nibbles {
    clock 1.mhz()
    out bus: 4 pins
    in tx: u32 shift left 32
    loop {
        bus = tx.next(4)
        wait 4
    }
}

async fn main() {
    let h = nibbles.load(bus = GPIO16).start()
    var i: u32 = 0
    while i < 10 {
        await h.tx.push(if i == 0 { 0x12345678 } else if i == 1 { 0x9abcdef0 } else { 0 })
        i += 1
    }
}
