// mote: ir --after async --std ../../std --target attiny85 --verify
// Heartbeat + console on the micro executor (docs/async.md): async main
// spawns two tasks, and each task is one poll function over its own
// state. The waits are Atomic<bool> flags that the interrupts set (§9):
// the heartbeat waits for the timer, the console for a received byte
// through read_byte, whose state is nested in the console's (fut0) and is
// no task of its own. The console's line buffer lives across the wait,
// so it is a field of console.state.
use hal.devices.attiny85.{PORTB}

static TICK: Atomic<bool> = Atomic.new(false)
static RX_READY: Atomic<bool> = Atomic.new(false)
static RX: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn timer() { TICK.store(true) }

#[isr(PCINT0)]
fn received() { RX_READY.store(true) }

async fn heartbeat() -> never {
    loop {
        PORTB.pb0 ^= 1
        await TICK.wait()
    }
}

async fn read_byte() -> u8 {
    await RX_READY.wait()
    RX.load()
}

async fn console() -> never {
    var line: [u8; ..8] = []
    loop {
        let b = await read_byte()
        if b == 10 {
            line.clear()
        } else if line.push(b).is_none() {
            line.clear()
        }
    }
}

async fn main() {
    spawn heartbeat()
    spawn console()
}
