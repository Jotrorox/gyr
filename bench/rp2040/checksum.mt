// bench/checksum.mt on the RP2040: a Fletcher-style sum over a 32-byte
// table in flash, the result on GPIO0..GPIO5, as bench/c/rp2040/checksum.c.
use hal.gpio

const DATA: [u8; 32] = [
    0x4d, 0x6f, 0x74, 0x65, 0x20, 0x6f, 0x6e, 0x20, 0x61, 0x6e, 0x20, 0x41, 0x54, 0x74, 0x69, 0x6e,
    0x79, 0x38, 0x35, 0x3a, 0x20, 0x6f, 0x6e, 0x65, 0x20, 0x63, 0x68, 0x65, 0x63, 0x6b, 0x73, 0x75,
]

fn main() -> never {
    var a: u8 = 0
    var b: u8 = 0
    for x in DATA {
        a = a +% x
        b = b +% a
    }
    gpio.banks_on()
    gpio.function(0, 5)
    gpio.function(1, 5)
    gpio.function(2, 5)
    gpio.function(3, 5)
    gpio.function(4, 5)
    gpio.function(5, 5)
    SIO_GPIO_OE_SET = 0x3F
    SIO_GPIO_OUT = ((a ^ b) & 0x3F) as u32
    loop {}
}
