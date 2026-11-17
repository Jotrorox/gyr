// mote: size --std ../../../std --target esp32c3
// A UART echo with a ring buffer on the ESP32-C3 (Phase 3 task 56;
// test/rp2040/echo.mt on the RP2040): a task reads UART0 (RX on GPIO20, its
// receive interrupt waking it: hal.uart's read sleeps) into a 16-byte ring,
// main writes the ring back out on TX (GPIO21) at 115200 baud. The two hand
// over through a flag; a full ring drops the byte.
use hal.{gpio, uart}

static var ring: [u8; 16] = [0; 16]
static var head: u8 = 0
static var tail: u8 = 0
static READY: Atomic<bool> = Atomic.new(false)

async fn reader() -> never {
    var rx = uart.rx(GPIO20, baud = 115200)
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
    var tx = uart.tx(GPIO21, baud = 115200)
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
