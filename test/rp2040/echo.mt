// mote: size
// A UART echo with a ring buffer on the RP2040 (Phase 2 task 29's second
// program, here in the simulator; docs/fmt.md §2, docs/exec.md §13): a
// task reads UART0 (RX on GPIO1, its receive interrupt waking it) into a
// 16-byte ring, main writes the ring back out on TX (GPIO0) at 115200
// baud. The two hand over through a flag; a full ring drops the byte.
// test/hw/echo is the same program as a project, the one flashed on the
// Picos and measured against the gate's 900 bytes (docs/hw.md §13).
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
