// bench/counter.mt on the RP2040: a 5-bit counter on GPIO0..GPIO4, one
// step every 100 ms, written through the SIO's GPIO_OUT, as
// bench/c/rp2040/counter.c.
use hal.{gpio, timer}

fn main() -> never {
    gpio.banks_on()
    gpio.function(0, 5)
    gpio.function(1, 5)
    gpio.function(2, 5)
    gpio.function(3, 5)
    gpio.function(4, 5)
    SIO_GPIO_OE_SET = 0x1F
    var n: u32 = 0
    loop {
        SIO_GPIO_OUT = n & 0x1F
        n = n +% 1
        timer.delay(100.ms())
    }
}
