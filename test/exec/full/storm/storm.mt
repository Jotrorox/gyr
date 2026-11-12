// mote: size --tasks
// A Channel with an ISR producer and a task consumer under an interrupt
// storm (storm.run.sim: 400 falling edges of GPIO3 at irregular spacing,
// with bursts 4 µs apart, faster than the consumer's 30 µs per item).
// The ISR numbers each item it gets into the channel and counts the ones
// a full channel refused; the consumer checks that it receives 0, 1, 2,
// … each once and in order, and when the storm is over (50 ms without an
// item, with_timeout) logs produced = consumed + rejected.
use exec.full.{Channel, with_timeout}
use fmt
use hal.{gpio, timer, uart}

static CH: Channel<u16, 8> = Channel.new()
static PRODUCED: Atomic<u16> = Atomic.new(0)
static REJECTED: Atomic<u16> = Atomic.new(0)
static NEXT: Atomic<u16> = Atomic.new(0)

#[isr(IO_IRQ_BANK0)]
fn storm() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    PRODUCED.add(1)
    let n = NEXT.load()
    if CH.try_send(n) {
        NEXT.store(n +% 1)
    } else {
        REJECTED.add(1)
    }
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    gpio.pin(GPIO3).input(pullup).leak()   // the ISR reads its edges
    IO_BANK0_PROC0_INTE0 = 1 << 14         // GPIO3: falling edge
    NVIC_ISER.io_irq_bank0 = 1
    var expect: u16 = 0
    var consumed: u16 = 0
    var wrong: u16 = 0
    loop {
        match await with_timeout(50.ms(), CH.recv()) {
            Ok(v) => {
                if v != expect { wrong += 1 }
                expect = v +% 1
                consumed += 1
                timer.delay(30.us())
            }
            Err(_) => break,
        }
    }
    log.info("produced {} consumed {} rejected {} out of order {}", PRODUCED.load(), consumed,
        REJECTED.load(), wrong)
    if PRODUCED.load() == consumed + REJECTED.load() && wrong == 0 {
        log.info("no item lost")
    }
    loop {
        await timer.after(1.s())
    }
}
