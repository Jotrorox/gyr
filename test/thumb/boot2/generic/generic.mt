// mote: build --asm
// [target] boot2 = "generic_03h" (mote.toml) puts the RP2040's generic
// second stage in front of the vector table (docs/thumb.md §2): the SSI
// off, SCK at clk_sys / 4, 32-bit frames in EEPROM-read mode, XIP as the
// serial 0x03 read with a 24-bit address, the SSI on, then the exit of
// every second stage: back to a caller, or (lr 0, from the boot ROM)
// VTOR, the MSP and the reset vector from the table at 0x10000100. Its 52
// bytes of code, the pool, zeros and the CRC-32 in the last four bytes.
fn main() -> never {
    loop {}
}
