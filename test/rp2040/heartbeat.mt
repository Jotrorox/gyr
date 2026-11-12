// mote: size
// test/hw/attiny85/heartbeat on the RP2040 (docs/exec.md §13): the
// heartbeat on the Pico's LED (GPIO25), the button between GPIO2 and GND,
// every toggle logged through std.fmt on UART0's TX (GPIO0) at 115200
// baud. The program is the AVR's with the RP2040's pins and its UART for
// the soft one; the log's text names the pins it uses.
use fmt
use hal.{gpio, pcint, timer, uart}

static BEAT: Atomic<bool> = Atomic.new(false)
static PRESS: Atomic<bool> = Atomic.new(false)

async fn button() -> never {
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn)
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { PRESS.store(true) }
    }
}

async fn logger() -> never {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    var beats: u16 = 0
    var presses: u16 = 0
    log.info("heartbeat: led GPIO25, button GPIO2")
    loop {
        let beat = select {
            _ = BEAT.wait() => true,
            _ = PRESS.wait() => false,
        }
        if beat {
            beats +%= 1
            log.info("led GPIO25 toggle {}", beats)
        } else {
            presses +%= 1
            log.info("button GPIO2 toggle {}", presses)
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    spawn button()
    spawn logger()
    loop {
        led.toggle()
        BEAT.store(true)
        await timer.after(500.ms())
    }
}
