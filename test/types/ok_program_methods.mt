// mote: check
// Every method of the handle and of its streams, with its type. load()
// claims its pins (docs/program.md §14.1), so run passes its callers' on.
use hal.device.Pin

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

#[claim(a, b)]
async fn run(a: Pin, b: Pin) -> u8 {
    let loaded = echo.load(tx_pin = b, rx_pin = a)
    loaded.set_clock(2.mhz())
    loaded.irq_set(1)
    let running = loaded.start()
    running.restart()
    await running.irq(3)
    running.irq_set(0)
    running.irq_clear(7)
    let sent: bool = running.tx.try_push(7)
    await running.tx.push(8)
    let got: Option<u8> = running.rx.try_pop()
    let word: u8 = await running.rx.pop()
    let stopped = running.stop()
    let again = stopped.start()
    if sent { word } else { got.unwrap_or(0) }
}
