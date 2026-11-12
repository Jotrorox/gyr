// hal.thumb: a Thumb assembler for the comptime interpreter (docs/thumb.md
// §14). It assembles the few ARMv6-M instructions a piece of code that
// runs before the program needs — the RP2040's second-stage loader
// (hal/devices/rp2040/boot2.mt) — into bytes a constant holds:
//
//     use hal.thumb
//     var a = thumb.new()
//     let done = thumb.label(&mut a)
//     thumb.movs(&mut a, thumb.R0, 1)
//     thumb.b(&mut a, thumb.NE, done)
//     thumb.here(&mut a, done)
//     thumb.bx(&mut a, thumb.LR)
//     let bytes = thumb.assemble(&a)
//
// Every function runs only at compile time. Branches may name a label
// placed later; `ldr_lit` loads a word from the literal pool, which
// `assemble` puts after the code, word-aligned, each value once. The code
// is position independent as long as it is placed at a word-aligned
// address: every branch and literal load is relative to the PC. A
// mistake (an immediate out of range, a branch or literal out of reach, a
// table full) fails the assertion beside it, at compile time.

pub const MAX_CODE: usize = 512    // halfwords of one program
pub const MAX_LABELS: usize = 32
pub const MAX_FIXES: usize = 64    // branches and literal loads resolved by assemble
pub const MAX_LITS: usize = 32     // distinct literal words

// Registers.
pub const R0: u8 = 0
pub const R1: u8 = 1
pub const R2: u8 = 2
pub const R3: u8 = 3
pub const R4: u8 = 4
pub const R5: u8 = 5
pub const R6: u8 = 6
pub const R7: u8 = 7
pub const SP: u8 = 13
pub const LR: u8 = 14
pub const PC: u8 = 15

// Conditions of b<c>, as the encoding numbers them.
pub const EQ: u8 = 0
pub const NE: u8 = 1
pub const HS: u8 = 2
pub const LO: u8 = 3
pub const MI: u8 = 4
pub const PL: u8 = 5
pub const HI: u8 = 8
pub const LS: u8 = 9
pub const GE: u8 = 10
pub const LT: u8 = 11
pub const GT: u8 = 12
pub const LE: u8 = 13
pub const AL: u8 = 14              // b: always

const FIX_B: u8 = 0                // b<c> or b to a label
const FIX_BL: u8 = 1               // bl to a label
const FIX_LIT: u8 = 2              // ldr Rt, [pc, #imm] of a literal
const UNPLACED: u16 = 0xFFFF

pub struct Fix {
    pub at: u16,                   // the instruction's halfword
    pub kind: u8,
    pub cond: u8,                  // FIX_B: the condition
    pub target: u8,                // the label, or the literal
}

pub struct Asm {
    pub code: [u16; ..MAX_CODE],
    pub labels: [u16; ..MAX_LABELS],   // the halfword each label is placed at
    pub fixes: [Fix; ..MAX_FIXES],
    pub lits: [u32; ..MAX_LITS],
}

#[comptime]
pub fn new() -> Asm {
    Asm { code: [], labels: [], fixes: [], lits: [] }
}

// A new label, to be placed by here().
#[comptime]
pub fn label(a: &mut Asm) -> u8 {
    assert(a.labels.len() < MAX_LABELS)
    a.labels.push(UNPLACED)
    (a.labels.len() - 1) as u8
}

// Places l at the next instruction.
#[comptime]
pub fn here(a: &mut Asm, l: u8) {
    assert(a.labels[l as usize] == UNPLACED)
    a.labels[l as usize] = a.code.len() as u16
}

#[comptime]
fn put(a: &mut Asm, hw: u32) {
    assert(a.code.len() < MAX_CODE)
    a.code.push(hw as u16)
}

#[comptime]
fn fix(a: &mut Asm, kind: u8, cond: u8, target: u8) {
    assert(a.fixes.len() < MAX_FIXES)
    a.fixes.push(Fix { at: a.code.len() as u16, kind: kind, cond: cond, target: target })
}

#[comptime]
fn low(r: u8) -> u32 {
    assert(r < 8)
    r as u32
}

// movs Rd, #imm8
#[comptime]
pub fn movs(a: &mut Asm, rd: u8, imm: u32) {
    assert(imm < 256)
    put(a, 0x2000 | low(rd) << 8 | imm)
}

// cmp Rn, #imm8
#[comptime]
pub fn cmp_i(a: &mut Asm, rn: u8, imm: u32) {
    assert(imm < 256)
    put(a, 0x2800 | low(rn) << 8 | imm)
}

// adds Rdn, #imm8
#[comptime]
pub fn adds_i(a: &mut Asm, rdn: u8, imm: u32) {
    assert(imm < 256)
    put(a, 0x3000 | low(rdn) << 8 | imm)
}

// The data-processing instructions of two low registers.
#[comptime]
fn alu(a: &mut Asm, op: u32, rdn: u8, rm: u8) {
    put(a, 0x4000 | op << 6 | low(rm) << 3 | low(rdn))
}

#[comptime]
pub fn ands(a: &mut Asm, rdn: u8, rm: u8) {
    alu(a, 0, rdn, rm)
}

#[comptime]
pub fn orrs(a: &mut Asm, rdn: u8, rm: u8) {
    alu(a, 12, rdn, rm)
}

#[comptime]
pub fn tst(a: &mut Asm, rn: u8, rm: u8) {
    alu(a, 8, rn, rm)
}

#[comptime]
pub fn cmp(a: &mut Asm, rn: u8, rm: u8) {
    alu(a, 10, rn, rm)
}

#[comptime]
pub fn bics(a: &mut Asm, rdn: u8, rm: u8) {
    alu(a, 14, rdn, rm)
}

// str / ldr Rt, [Rn, #off]: a word at a multiple of 4 below 128.
#[comptime]
fn mem_i(a: &mut Asm, op: u32, rt: u8, rn: u8, off: u32) {
    assert(off % 4 == 0 && off < 128)
    put(a, op | off / 4 << 6 | low(rn) << 3 | low(rt))
}

#[comptime]
pub fn str(a: &mut Asm, rt: u8, rn: u8, off: u32) {
    mem_i(a, 0x6000, rt, rn, off)
}

#[comptime]
pub fn ldr(a: &mut Asm, rt: u8, rn: u8, off: u32) {
    mem_i(a, 0x6800, rt, rn, off)
}

// str / ldr Rt, [Rn, Rm]
#[comptime]
pub fn str_r(a: &mut Asm, rt: u8, rn: u8, rm: u8) {
    put(a, 0x5000 | low(rm) << 6 | low(rn) << 3 | low(rt))
}

#[comptime]
pub fn ldr_r(a: &mut Asm, rt: u8, rn: u8, rm: u8) {
    put(a, 0x5800 | low(rm) << 6 | low(rn) << 3 | low(rt))
}

// ldr Rt, =value: a word of the literal pool.
#[comptime]
pub fn ldr_lit(a: &mut Asm, rt: u8, value: u32) {
    var k: usize = 0
    while k < a.lits.len() && a.lits[k] != value {
        k += 1
    }
    if k == a.lits.len() {
        assert(k < MAX_LITS)
        a.lits.push(value)
    }
    fix(a, FIX_LIT, 0, k as u8)
    put(a, 0x4800 | low(rt) << 8)
}

// b<c> to a label (cond AL: b).
#[comptime]
pub fn b(a: &mut Asm, cond: u8, l: u8) {
    assert(cond <= AL)
    fix(a, FIX_B, cond, l)
    put(a, 0)
}

// bl to a label.
#[comptime]
pub fn bl(a: &mut Asm, l: u8) {
    fix(a, FIX_BL, AL, l)
    put(a, 0)
    put(a, 0)
}

#[comptime]
pub fn bx(a: &mut Asm, rm: u8) {
    assert(rm < 16)
    put(a, 0x4700 | (rm as u32) << 3)
}

// push {list[, lr]}: list a mask of r0..r7.
#[comptime]
pub fn push(a: &mut Asm, list: u32, lr: bool) {
    assert(list < 256 && (list != 0 || lr))
    put(a, 0xB400 | (lr as u32) << 8 | list)
}

// pop {list[, pc]}
#[comptime]
pub fn pop(a: &mut Asm, list: u32, pc: bool) {
    assert(list < 256 && (list != 0 || pc))
    put(a, 0xBC00 | (pc as u32) << 8 | list)
}

// ldmia Rn(!), {list}: written back unless Rn is in the list.
#[comptime]
pub fn ldm(a: &mut Asm, rn: u8, list: u32) {
    assert(list != 0 && list < 256)
    put(a, 0xC800 | low(rn) << 8 | list)
}

// msr msp, Rn
#[comptime]
pub fn msr_msp(a: &mut Asm, rn: u8) {
    assert(rn < 13)
    put(a, 0xF380 | rn as u32)
    put(a, 0x8808)
}

// The bytes: the code, then (word-aligned) the literal pool, with every
// branch and literal load resolved.
#[comptime]
pub fn assemble(a: &Asm) -> [u8; ..2048] {
    var code = a.code
    let n = code.len()
    let pool = (n * 2 + 2) / 4 * 4          // the pool's byte offset
    for f in a.fixes {
        let at = f.at as usize
        let pc = at * 2 + 4
        if f.kind == FIX_LIT {
            let to = pool + 4 * (f.target as usize)
            let base = pc / 4 * 4
            assert(to >= base && to - base <= 1020)
            code[at] = code[at] | ((to - base) / 4) as u16
            continue
        }
        let t = a.labels[f.target as usize]
        assert(t != UNPLACED)
        // the offset from the PC, in two's complement
        let off = ((t as u32) * 2) -% (pc as u32)
        if f.kind == FIX_BL {
            let s = off >> 31
            assert(off < 0x0100_0000 || off >= 0xFF00_0000)
            let j1 = (~(off >> 23 ^ s)) & 1
            let j2 = (~(off >> 22 ^ s)) & 1
            code[at] = (0xF000 | s << 10 | (off >> 12 & 0x3FF)) as u16
            code[at + 1] = (0xD000 | j1 << 13 | j2 << 11 | (off >> 1 & 0x7FF)) as u16
        } else if f.cond == AL {
            assert(off < 0x800 || off >= 0xFFFF_F800)
            code[at] = (0xE000 | (off >> 1 & 0x7FF)) as u16
        } else {
            assert(off < 0x100 || off >= 0xFFFF_FF00)
            code[at] = (0xD000 | (f.cond as u32) << 8 | (off >> 1 & 0xFF)) as u16
        }
    }
    var out: [u8; ..2048] = []
    for hw in code {
        out.push((hw & 0xFF) as u8)
        out.push((hw >> 8) as u8)
    }
    while out.len() < pool {
        out.push(0)
    }
    for v in a.lits {
        out.push((v & 0xFF) as u8)
        out.push((v >> 8 & 0xFF) as u8)
        out.push((v >> 16 & 0xFF) as u8)
        out.push((v >> 24) as u8)
    }
    out
}
