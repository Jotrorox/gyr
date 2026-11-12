// mote: flash --target attiny85 --dry-run --programmer cmsis-dap
// An AVR part's manifest has no SWD: a CMSIS-DAP probe is refused for it
// (docs/flash.md §10.7).
fn main() -> never {
    loop {}
}
