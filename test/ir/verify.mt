// mote: ir --after lower --verify
// The program test/unit/test_ir.c breaks on purpose: it lowers this,
// removes or retypes one instruction, and checks that the verifier names
// that instruction (docs/ir.md §6).
fn pick(a: u8, b: u8) -> u8 {
    if a < b { a } else { b +% 1 }
}

fn twice(x: u8) -> u8 { pick(x, x) }
