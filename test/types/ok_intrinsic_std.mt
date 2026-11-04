// mote: check --target attiny85
// The standard library's built-ins are plain calls to a program: the
// micro executor's pending() and hal.power's sleep, written with them.
use hal.power
use exec.event

async fn waits() { await event.pending() }

fn main() { power.sleep(Mode.Idle, wake_on = [PCINT0]) }
