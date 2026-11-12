// mote: size --events
// The receiver's bytes reach a second task through a Channel: each event
// has one waiter (the reader the UART's slot, the printer the channel's
// receiver slot, the reader the channel's sender slot when it is full).
use exec.full.{Channel}
use hal.{timer, uart}

static BYTES: Channel<u8, 16> = Channel.new()

async fn reader(rx: uart.Rx) -> never {
    var r = rx
    loop {
        let b = await r.read()
        await BYTES.send(b)
    }
}

async fn printer() -> never {
    var tx = uart.tx(GPIO0, baud = 115200)
    loop {
        let b = await BYTES.recv()
        await tx.write(b)
    }
}

async fn main() {
    spawn reader(uart.rx(GPIO1, baud = 115200))
    spawn printer()
    loop {
        await timer.after(1.s())
    }
}
