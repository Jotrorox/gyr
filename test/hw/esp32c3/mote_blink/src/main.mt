// mote: size --tasks
// Blink on the ESP32-C3 SuperMini's LED, GPIO8 (active low), at 1 Hz on
// the executor: the SYSTIMER's comparator routed through the interrupt
// matrix wakes the core from wfi (docs/rv32.md §4.1), and every toggle is
// logged on the USB-Serial-JTAG console, which `mote flash --monitor`
// decodes.
use fmt
use hal.{gpio, timer, usbjtag}

async fn main() -> never {
    var log = fmt.logger(usbjtag.tx())
    let led = gpio.output(gpio.pin(GPIO8))
    var n: u32 = 0
    loop {
        led.toggle()
        n +%= 1
        log.info("blink {}", n)
        await timer.after(500.ms())
    }
}
