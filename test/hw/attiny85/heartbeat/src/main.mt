// mote: size
// The heartbeat and debounced button of accept/ with every toggle logged
// through std.fmt (docs/fmt.md), for the hardware gate (docs/hw.md §6):
// the heartbeat on the board's LED (PB1), the button between PB0 and GND,
// the log on PB2 at 115200 baud. A byte at 115200 baud holds interrupts
// off for 87 us, well inside the 993 us tick, so logging loses no tick
// (at 9600 baud a byte takes 1.04 ms and could swallow one). PB2 carries
// the log, so the relay of accept/ has no pin here: a press is logged
// instead. One task owns the logger; the heartbeat and the button hand
// their events over through two flags.
use fmt
use hal.{gpio, pcint, timer, uart}

static BEAT: Atomic<bool> = Atomic.new(false)
static PRESS: Atomic<bool> = Atomic.new(false)

async fn button() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    pcint.enable(btn)
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { PRESS.store(true) }
    }
}

async fn logger() -> never {
    var log = fmt.logger(uart.soft_tx(PB2, baud = 115200))
    var beats: u16 = 0
    var presses: u16 = 0
    log.info("heartbeat: led PB1, button PB0")
    loop {
        let beat = select {
            _ = BEAT.wait() => true,
            _ = PRESS.wait() => false,
        }
        if beat {
            beats +%= 1
            log.info("led PB1 toggle {}", beats)
        } else {
            presses +%= 1
            log.info("button PB0 toggle {}", presses)
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(PB1).output()
    spawn button()
    spawn logger()
    loop {
        led.toggle()
        BEAT.store(true)
        await timer.after(500.ms())
    }
}
