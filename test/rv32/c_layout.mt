// mote: check --layout --target rv32full
// A c-layout struct on the rv32full part is laid out by the RISC-V psABI's
// ILP32 (docs/cabi.md §3, docs/rv32.md §14), whose alignments
// for every type Mote lets cross are the AAPCS's: u64 8-aligned, so is
// the struct that holds one. The numbers are clang's and riscv64-elf-gcc's
// (-march=rv32imac -mabi=ilp32, _Static_assert on offsetof and sizeof).
struct In c { a: u8, b: u16 }
struct Out c {
    flag: bool,
    inner: In,
    p: *u8,
    q: *mut In,
    tail: [u16; 3],
    last: u8,
    big: u64,
}
struct W c { c: u8, x: i64, y: u32 }
