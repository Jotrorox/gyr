// mote: size
// test/exec/block/after on the RP2040 (docs/exec.md §3.3, §13): a plain
// fn main blocks on timer.after(500.ms()), which starts the tick (the
// manifest's tick_start: TIMER's alarm 0 every millisecond) and latches
// the events before each poll; GPIO25 toggles after each wait.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(GPIO25).output()
    loop {
        timer.after(500.ms()).block()
        led.toggle()
    }
}
