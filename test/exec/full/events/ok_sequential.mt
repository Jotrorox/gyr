// mote: size --events
// One task waits for the same edge again and again, in sequence and
// through an async fn it awaits, and in two arms of one select: it is
// always one waiter.
use hal.{gpio, pcint, timer}

async fn press(b: &gpio.Input) {
    await b.edge(falling)
    await timer.after(20.ms())
}

async fn button(b: gpio.Input) -> never {
    loop {
        await b.edge(falling)
        await press(&b)
        let _: u8 = select {
            _ = b.edge(falling) => 1,
            _ = press(&b) => 2,
        }
    }
}

async fn main() {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn, edge = falling)
    spawn button(btn)
    loop {
        await timer.after(1.s())
    }
}
