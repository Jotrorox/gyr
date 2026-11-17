// mote: sim --std ../../../std --target esp32c3 --until 1250us
// The RV32 backend on the ESP32-C3's manifest (docs/manifest.md §24.9):
// a program without interrupts builds (the image at RISCV.boot, in the
// cache's instruction window) and runs on the C3's machine. hal.gpio's
// esp file drives the SuperMini's LED on GPIO8 through the GPIO matrix;
// the busy-wait delay toggles it every 500 µs, so at 1.25 ms, after the
// toggles at 0, 0.5 and 1 ms, GPIO_OUT has bit 8 set (at 0.4 ms set, at
// 0.6 ms clear, at 1.6 ms clear again: the period checked by hand).
use hal.{gpio, timer}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    loop {
        led.toggle()
        timer.delay(500.us())
    }
}
