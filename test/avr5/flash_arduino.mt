// mote: flash --dry-run --programmer arduino
// The "arduino" programmer (docs/flash.md §3): STK500v1 to the part's
// bootloader at 115200 baud (the Uno's optiboot), no chip erase; the image
// is built for it (SP set, docs/hw.md §9).
use hal.gpio

fn main() -> never {
    gpio.pin(PB5).output().set_high()
    loop {}
}
