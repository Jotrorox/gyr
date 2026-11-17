// mote: check
// rv32e, in the shape of the CH32V003's RV32EC core, has no physical
// memory protection (docs/security.md §2): its manifest declares no
// PROTECT, and mote.toml's [security] mpu = "guard" is refused.
fn main() -> never {
    loop {}
}
