// mote: size --target notick
// .block() on timer.after where no executor runs starts the tick with the
// manifest's tick_start() (docs/manifest.md §11, docs/exec.md §3.3); this
// project's device manifest has none, so the build is refused at the
// first such .block(), naming the device.
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        // error@+1: .block() on a wait for time needs the tick started, and the manifest of notick has no fn tick_start()
        timer.after(500.ms()).block()
        led.toggle()
    }
}
