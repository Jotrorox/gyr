// mote: check
// The RP2040's Cortex-M0+ has ARMv6-M's MPU (docs/security.md §2): no
// MemManage fault, no fault address, no stack limit, regions of a power of
// two. mote.toml's [security] mpu = "guard" is refused with the reasons.
fn main() -> never {
    loop {}
}
