// mote: check
// The CPU writes an 'in' stream and reads an 'out' one.
use hal.device.Pin

program blink {
    out led: 1 pin
    in level: u8
    loop {
        led = level.next()
    }
}

fn start(p: Pin) -> Option<u8> {
    let h = blink.load(led = p).start()
    h.level.try_pop() // error@+0: Fifo<u8> has no method 'try_pop'; its methods are push, try_push, dma_to
}
