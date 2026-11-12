// bench/uart.mt on the RP2040: "Hello, world!\n" at 9600 baud on GPIO1, a
// soft UART whose bit times come from TIMER's alarm 0 (104 us of its 1 us
// count, its flag polled as the AVR's Timer0 compare flag is), as
// bench/c/rp2040/uart.c.
use hal.gpio
use hal.gpio.Output

fn wait_bit() {
    while TIMER_INTR.alarm_0 == 0 {}
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 104
}

fn send(tx: &Output, b: u8) {
    tx.set_low()
    wait_bit()
    var x = b
    for i in 0..8 {
        if x & 1 != 0 { tx.set_high() } else { tx.set_low() }
        x = x >> 1
        wait_bit()
    }
    tx.set_high()
    wait_bit()
}

fn main() -> never {
    let tx = gpio.pin(GPIO1).output()
    tx.set_high()
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM0 = TIMER_TIMERAWL +% 104
    wait_bit()
    for b in "Hello, world!\n" {
        send(&tx, b)
    }
    loop {}
}
