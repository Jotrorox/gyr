// mote: size --std ../../../std --target esp32c3
// hal.cpu.restart on the ESP32-C3 (Phase 3 task 56): the manifest's RESET,
// RTC_CNTL_OPTIONS0's sw_sys_rst (docs/manifest.md §24.4). The program
// lights the LED, waits 100 µs and resets the part; the simulator's
// RTC_CNTL takes the store as the system reset (docs/sim_esp.md §9), and the
// boot starts over at RISCV.boot, at the 80 MHz the second stage leaves.
use hal.{cpu, gpio, timer}

fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    led.toggle()
    timer.delay(100.us())
    cpu.restart()
    loop {}
}
