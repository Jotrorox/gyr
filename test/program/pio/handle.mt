// mote: check --target rp2040
// Every method of the handle on the PIO engine (docs/program.md §14),
// in plain code: the futures by .block(). A stream taken out of the handle
// as a value (`let tx = h.tx`) carries nothing, as the handle does: the
// lowering once recursed on it. test/thumb_corpus.sh builds this and runs
// it on the simulator.
program echo {
    clock 1.mhz()
    in rx_pin: 1 pin
    out tx_pin: 1 pin
    in tx: u8 shift right 8
    out rx: u8 shift right 8
    loop {
        tx_pin = tx.next()
        rx.push(rx_pin)
    }
}

fn main() -> never {
    let loaded = echo.load(tx_pin = GPIO2, rx_pin = GPIO3)
    loaded.set_clock(2.mhz())
    let running = loaded.start()
    running.restart()
    let tx = running.tx
    let sent = tx.try_push(7)
    running.tx.push(8).block()
    let got = running.rx.try_pop()
    let stopped = running.stop()
    let again = stopped.start()
    let word = again.rx.pop().block()
    again.irq(3).block()
    loop {}
}
