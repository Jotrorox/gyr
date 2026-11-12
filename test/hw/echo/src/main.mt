// mote: size
// The UART echo with a ring buffer (Phase 2 task 29's second program,
// docs/hw.md §13), on UART0 at 115200 baud 8N1, RX on GPIO1, TX on GPIO0:
// a task reads each byte (UART0's receive interrupt, or its receive
// timeout, waking it) into a 16-byte ring; main writes the ring back out.
// The two hand over through a flag. A byte that finds the ring full is
// dropped; at one baud both ways the ring keeps up with the line, so a
// burst of any length comes back whole (test/hw/check_echo.sh checks it,
// on the simulator's log and on a board's). This is test/rp2040/echo.mt,
// as a project: test/hw/echo.sh flashes it on a Pico 2 (or, with
// --target rp2040, a Pico) and sends it the known byte sequence.
use hal.{gpio, uart}

static var ring: [u8; 16] = [0; 16]
static var head: u8 = 0
static var tail: u8 = 0
static READY: Atomic<bool> = Atomic.new(false)

async fn reader() -> never {
    var rx = uart.rx(GPIO1, baud = 115200)
    loop {
        let b = await rx.read()
        if head -% tail < 16 {
            ring[head & 15] = b
            head +%= 1
            READY.store(true)
        }
    }
}

async fn main() -> never {
    var tx = uart.tx(GPIO0, baud = 115200)
    spawn reader()
    loop {
        await READY.wait()
        READY.store(false)
        while tail != head {
            await tx.write(ring[tail & 15])
            tail +%= 1
        }
    }
}
