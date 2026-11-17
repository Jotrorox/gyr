// mote: build --lib -o libx.a
// A guard build programs the PMP in the image's startup (docs/security.md
// §10); a library has no startup of its own (docs/export.md §2), so
// [security] mpu = "guard" is refused for mote build --lib on RV32 too.
pub extern "C" fn mote_one() -> u8 { 1 }
