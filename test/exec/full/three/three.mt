// mote: size
// doc.pdf's size table, "3 cooperative tasks + 2 ISRs" (≤ 3 KB on the
// RP2350, ≤ 400 B on the ATtiny85's micro executor): on the full
// executor, a blinking LED, a sensor whose edges an ISR counts into a
// Channel, and a console that echoes what UART0's receive ISR puts into
// another. The ISRs do the minimum (doc.pdf: "read a register into a
// Channel … and wake"); the tasks do the work. async fn main sets up,
// spawns and returns: the executor runs the three tasks.
use exec.full.{Channel}
use hal.{gpio, timer, uart}

static EDGES: Channel<u16, 8> = Channel.new()
static RXQ: Channel<u8, 16> = Channel.new()
static SEEN: Atomic<u16> = Atomic.new(0)

// ISR 1: an edge of the sensor pin (GPIO2, falling), counted into EDGES.
#[isr(IO_IRQ_BANK0)]
fn sensor_edge() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    SEEN.add(1)
    let _ = EDGES.try_send(SEEN.load())
}

// ISR 2: UART0 received bytes, into RXQ.
#[isr(UART0_IRQ)]
fn uart_rx() {
    while UART0_FR.rxfe == 0 {
        let _ = RXQ.try_send(UART0_DR.data as u8)
    }
}

async fn blink(led: gpio.Output) -> never {
    var l = led
    loop {
        l.toggle()
        await timer.after(500.ms())
    }
}

async fn sensor(mark: gpio.Output) -> never {
    var m = mark
    loop {
        let n = await EDGES.recv()
        if n & 1 == 1 { m.set_high() } else { m.set_low() }
    }
}

async fn console(tx: uart.Tx<115200>) -> never {
    var t = tx
    loop {
        let b = await RXQ.recv()
        await t.write(b)
    }
}

async fn main() {
    let tx = uart.tx(GPIO0, baud = 115200)
    uart.rx(GPIO1, baud = 115200).leak()   // the ISR reads the FIFO
    UART0_IMSC = 0x50          // receive and receive-timeout interrupts
    uart0_irq_on()             // UART0 at the NVIC (the manifest knows its word)
    gpio.pin(GPIO2).input(pullup).leak()   // the ISR reads its edges
    IO_BANK0_PROC0_INTE0 = 1 << 10   // GPIO2: falling edge
    NVIC_ISER.io_irq_bank0 = 1
    spawn blink(gpio.pin(GPIO25).output())
    spawn sensor(gpio.pin(GPIO15).output())
    spawn console(tx)
}
