// mote: size
// The logged heartbeat of test/hw/attiny85/heartbeat on big5, a made-up
// avr5 part (hal/devices/big5): the micro executor through the manifest's
// exec_tick and exec_sleep, hal.pcint through pcint_on, the log on the
// hardware USART's TX (PD1) at 38400 baud through serial.tx. Nothing in
// src/ names the part. heartbeat.run.sim runs it.
use fmt
use hal.{gpio, pcint, timer}
use serial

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
    var log = fmt.logger(serial.tx(PD1, baud = 38400))
    var beats: u16 = 0
    var presses: u16 = 0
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
