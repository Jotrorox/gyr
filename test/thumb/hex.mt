// mote: build --target rp2040 -o -
// The image as Intel HEX on stdout (docs/thumb.md §2, §11): an extended
// linear address record (type 04) for 0x1000, the second stage's 256
// bytes from 0x10000000, then the bytes from CORTEX.vectors, 0x10000100;
// the bar goes to stderr.
fn main() -> never {
    SIO_GPIO_OE_SET = 1 << 25
    loop {}
}
