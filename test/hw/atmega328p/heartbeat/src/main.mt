// mote: size
// The logged heartbeat of test/hw/attiny85/heartbeat on the Uno: the
// heartbeat on its LED (PB5, D13), the button between PB0 (D8) and GND,
// every toggle logged through std.fmt on the hardware USART's TX, PD1
// (D1), which the Uno's USB-serial bridge carries to the host, at 38400
// baud (hal.usart). The relay has a pin to spare here, but the program is
// the Digispark's but for the pins and the sink: a press is a record.
use fmt
use hal.{gpio, pcint, timer, usart}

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
    var log = fmt.logger(usart.tx(PD1, baud = 38400))
    var beats: u16 = 0
    var presses: u16 = 0
    log.info("heartbeat: led PB5, button PB0")
    loop {
        let beat = select {
            _ = BEAT.wait() => true,
            _ = PRESS.wait() => false,
        }
        if beat {
            beats +%= 1
            log.info("led PB5 toggle {}", beats)
        } else {
            presses +%= 1
            log.info("button PB0 toggle {}", presses)
        }
    }
}

async fn main() -> never {
    let led = gpio.pin(PB5).output()
    spawn button()
    spawn logger()
    loop {
        led.toggle()
        BEAT.store(true)
        await timer.after(500.ms())
    }
}
