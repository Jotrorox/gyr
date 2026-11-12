// mote: size --target rp2350
// PIO blocks are placed for the whole image, not per core
// (docs/cores.md §3, docs/program.md §12.4, §14.5): core 0 loads two
// 20-instruction programs and core 1 a third, so the three take PIO0,
// PIO1 and the RP2350's PIO2, one each (two never fit one block's 32
// slots; at 10 kHz, so a run keeps few pin changes); err_pio_blocks.mt adds
// a fourth on core 1, which fits none.
program a {
    clock 10.khz()
    out p: 1 pin
    loop {
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
    }
}

program b {
    clock 10.khz()
    out p: 1 pin
    loop {
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
        p = 1
        p = 0
    }
}

program c {
    clock 10.khz()
    out p: 1 pin
    loop {
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
        p = 0
        wait 1
        p = 1
        wait 1
    }
}

core 1 {
    let z = c.load(p = GPIO4).start()
    loop {}
}

fn main() -> never {
    let x = a.load(p = GPIO2).start()
    let y = b.load(p = GPIO3).start()
    loop {}
}
