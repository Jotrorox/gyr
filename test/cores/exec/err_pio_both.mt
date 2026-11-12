// mote: size
// A PIO block's first interrupt, PIO0_IRQ_0, awaited by both programs: its
// enables (PIO0_IRQ0_INTE) are one register for both cores, so each
// core's handler would turn off and take the other's sources; the waits on
// one block belong to one core's program (docs/cores.md §2).
program tick {
    clock 1.mhz()
    in  tx: u32 shift left 1
    out p: 1 pin
    loop {
        p = tx.next()
    }
}

program tock {
    clock 1.mhz()
    in  tx: u32 shift left 1
    out p: 1 pin
    loop {
        p = tx.next()
    }
}

// error@+1: vector PIO0_IRQ_0 has a handler in the programs of core 0 and core 1, hal.engines.pio.irq0.woken, whose interrupt enables are one register for both cores: give the waits on this peripheral to one core's program (docs/cores.md §2)
core 1 {
    async fn main() -> never {
        let t = tock.load(p = GPIO3).start()
        loop {
            await t.tx.push(1)
        }
    }
}

async fn main() -> never {
    let t = tick.load(p = GPIO2).start()
    loop {
        await t.tx.push(1)
    }
}
