// mote: flash --target rp2350 --dry-run --programmer cmsis-dap --probe /dev/hidraw7
// The RP2350's plan (docs/flash.md §10.5): no multidrop TARGETSEL, its own
// DPIDR and TARGETID, the boot ROM's state reset (SR) and the flash's
// address translation reset (RA) before the flash functions.
fn main() -> never {
    loop {}
}
