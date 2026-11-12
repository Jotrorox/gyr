// mote: size --events
// Two tasks read UART0's receiver: it has one waker slot.
use hal.{timer, uart}

async fn echo(rx: &mut uart.Rx) -> never {
    loop {
        // error@+1: the event @hal.uart.irq.RX has two waiters: task echo waits for it here, and task main can be waiting for it at the same time; an event wakes one waiter, so give its waits to one task and hand on what it sees through a Channel or a Signal (docs/exec.md §14.6)
        let _ = await rx.read()
    }
}

async fn main() {
    var rx = uart.rx(GPIO1, baud = 115200)
    spawn echo(&mut rx)
    loop {
        await timer.after(1.s())
        let _ = await rx.read()
    }
}
