// mote: debug --dump --target rv32full
// The ELF file beside an RV32 image (docs/rv32.md §8, docs/debug.md): machine
// RISC-V with the RVC flag, symbols without a Thumb bit, .debug_frame's CIE
// with ra (x1) as the return address column and the CFA on sp (x2), each
// function's rows from its prologue (addi sp ; sw ra) and epilogue, and the
// line table, which mote's own reader checks.
static var n: u32 = 3

fn twice(x: u32) -> u32 { x *% 2 +% n }

fn main() -> never {
    loop { n = twice(n) }
}
