// mote: size
// The Phase 1 acceptance program (test/exec/accept.mt, doc.pdf: "heartbeat
// plus a debounced button on an ATtiny85 in <= 220 bytes of flash and <= 8
// bytes of RAM including both task states") on the Digispark's pins: the
// heartbeat on the board's LED (PB1), the button between PB0 and GND
// (pulled up), the relay on PB2; PB3/PB4 are USB and PB5 is reset. The
// image is the one `mote flash` writes behind the micronucleus bootloader
// (mote.toml): its vector table keeps vectors 0..2 and its startup sets
// SP (docs/hw.md §4).
use hal.{gpio, pcint, timer}

async fn button() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    pcint.enable(btn)
    let relay = gpio.pin(PB2).output()
    loop {
        await btn.edge()
        await timer.after(20.ms())
        if btn.is_low() { relay.toggle() }
    }
}

async fn main() -> never {
    let led = gpio.pin(PB1).output()
    spawn button()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
