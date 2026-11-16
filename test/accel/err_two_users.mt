// mote: size --events --target rp2350
// The engine serves one message at a time (docs/accel.md §4): two tasks
// that may hash at once both wait for its DMA channel's interrupt, and the
// two-waiters check refuses them, as it refuses any event with two
// waiters. In software (the RP2040, or [accel] sha256 = "software") the
// same program is accepted: the software completes before it could wait.
use hal.timer
use std.crypto.sha256

const ABC: [u8; 3] = "abc"

static var OUT: [u8; 32] = [0; 32]

async fn left() -> never {
    loop {
        OUT = await sha256.hash(&ABC)
        await timer.after(1.ms())
    }
}

async fn right() -> never {
    loop {
        OUT = await sha256.hash(&ABC)
        await timer.after(1.ms())
    }
}

async fn main() {
    spawn left()
    spawn right()
    loop {
        await timer.after(1.s())
    }
}
