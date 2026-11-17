// mote: size --std ../../../std --target esp32c3 --exec full
// doc.pdf's "3 cooperative tasks + 2 ISRs" on the ESP32-C3 (Phase 3 task
// 56; test/exec/full/three/three.mt on the RP2040): on the full executor,
// the SuperMini's LED blinking, a sensor whose falling edges on GPIO9 an
// ISR on the source GPIO counts into a Channel, and a console that echoes
// what UART0's receive ISR puts into another. The startup routes both
// sources and SYSTIMER_TARGET0, the executor's alarm, to CPU lines of the
// interrupt matrix (docs/rv32.md §4.1).
use exec.full.{Channel}
use hal.{gpio, pcint, timer, uart}

static EDGES: Channel<u16, 8> = Channel.new()
static RXQ: Channel<u8, 16> = Channel.new()
static SEEN: Atomic<u16> = Atomic.new(0)

// ISR 1: an edge of the sensor pin (GPIO9, falling), counted into EDGES.
#[isr(GPIO)]
fn sensor_edge() {
    GPIO_STATUS_W1TC = GPIO_STATUS as u32
    SEEN.add(1)
    let _ = EDGES.try_send(SEEN.load())
}

// ISR 2: UART0 received bytes, into RXQ.
#[isr(UART0)]
fn uart_rx() {
    while UART0_STATUS.rxfifo_cnt != 0 {
        let _ = RXQ.try_send(UART0_FIFO.rxfifo_rd_byte as u8)
    }
    UART0_INT_CLR = 1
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
    let tx = uart.tx(GPIO21, baud = 115200)
    uart.rx(GPIO20, baud = 115200).leak()   // the ISR reads the FIFO
    UART0_CONF1.rxfifo_full_thrhd = 0
    UART0_INT_CLR = 1
    UART0_INT_ENA = 1                       // rxfifo_full: a byte in the FIFO
    let s = gpio.input(gpio.pin(GPIO9), pullup)
    pcint.enable(s, falling)
    s.leak()                                // the ISR reads its edges
    spawn blink(gpio.output(gpio.pin(GPIO8)))
    spawn sensor(gpio.output(gpio.pin(GPIO10)))
    spawn console(tx)
}
