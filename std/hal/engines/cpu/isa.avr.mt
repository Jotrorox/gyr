// The cpu engine on AVR (docs/program.md §17.5): the routine's machine
// code, each instruction with its cycles from the datasheet's instruction
// set summary for the classic cores (the ATtiny85's avr25 and the
// ATmega328P's avr5 take the same: ld, st, ldd, std 2, rjmp, ijmp 2,
// icall 3, ret 4, a branch 1 or 2 taken, a skip 1, or 2 over one word).
//
// Registers: r1 zero; Y (r28:r29) the program's state; X (r26:r27) group
// 0's PINx, Z (r30:r31) group 1's (another group's for a moment); r24,
// r25 the pin writes' temporaries; r18..r21 an expression's; r23 a
// padding loop's counter; r2..r17 and r22 what the walker allocates, kept
// in the state between calls. A pin is driven by writing its bit to PINx,
// which toggles it (the datasheet's "Toggling the Pin"): no other pin of
// the port is touched, so nothing that runs between two calls is undone.

use std.program.{Header, Body, Block, E, Un, Bin, IrqOp, Dir, Span, Msg, msg, put, put_num, put_name, fail}

pub const MAX_CODE: usize = 256   // halfwords (AVR words) of a routine
pub const STATES: u32 = 2         // programs at once (State slots)
pub const ISA: u8 = 0

// The core the routine is checked for (cpu.mt's Contract): the AVR's one.
#[comptime]
pub fn isa_kind(sp: Span) -> u8 { ISA }

// The state's layout (hal.avr.mt's State): Y + these.
pub const S_RING: u8 = 0
pub const S_ORING: u8 = 16
pub const S_RES: u8 = 32
pub const S_STATUS: u8 = 34
pub const S_RUN: u8 = 35
pub const S_FLAGS: u8 = 36
pub const S_SREG: u8 = 37
pub const S_HEAD: u8 = 38
pub const S_TAIL: u8 = 39
pub const S_OHEAD: u8 = 40
pub const S_OTAIL: u8 = 41
pub const S_PTR: u8 = 42
pub const S_MASK: u8 = 50
pub const S_SEEN: u8 = 58
pub const S_REGS: u8 = 59
pub const REGS_MAX: u8 = 24
// isr mode (isr.mt): the slots NEXT, ADV, REGF and the timer's count at a
// region's start, RAW, take the first five bytes of the kept registers'
// space, which then start at S_IREGS
pub const S_SLOT: u8 = 59
pub const S_RAW: u8 = 62
pub const S_IREGS: u8 = 64

const T0: u8 = 24
const T1: u8 = 25
const PADR: u8 = 23
const EXR: u8 = 18          // r18..r21: an expression's value
const XL: u8 = 26
const XH: u8 = 27
const YL: u8 = 28
const YH: u8 = 29
const ZL: u8 = 30
const ZH: u8 = 31
const SREG_IO: u8 = 0x3F

// Fix kinds.
const FX_RJMP: u8 = 0
const FX_BR: u8 = 1
const FX_LO: u8 = 2         // ldi of a label's word offset, low byte
const FX_HI: u8 = 3

// ---- encodings ---------------------------------------------------------------

#[comptime]
fn rr(op: u16, d: u8, r: u8) -> u16 {
    op | ((r as u16 & 0x10) << 5) | (d as u16) << 4 | (r as u16 & 0xF)
}

#[comptime]
fn ldi(g: &mut Gen, h: &Header, d: u8, k: u8) {
    emit(g, h, 0xE000 | ((k as u16 & 0xF0) << 4) | ((d as u16 - 16) << 4) | (k as u16 & 0xF), 1)
}

#[comptime]
fn imm(g: &mut Gen, h: &Header, op: u16, d: u8, k: u8) {
    emit(g, h, op | ((k as u16 & 0xF0) << 4) | ((d as u16 - 16) << 4) | (k as u16 & 0xF), 1)
}

#[comptime]
fn mov(g: &mut Gen, h: &Header, d: u8, r: u8) {
    if d != r {
        emit(g, h, rr(0x2C00, d, r), 1)
    }
}

#[comptime]
fn movw(g: &mut Gen, h: &Header, d: u8, r: u8) {
    emit(g, h, 0x0100 | ((d as u16 / 2) << 4) | (r as u16 / 2), 1)
}

#[comptime]
fn alu(g: &mut Gen, h: &Header, op: u16, d: u8, r: u8) {
    emit(g, h, rr(op, d, r), 1)
}

const ADD: u16 = 0x0C00
const ADC: u16 = 0x1C00
const SUB: u16 = 0x1800
const SBC: u16 = 0x0800
const AND: u16 = 0x2000
const EOR: u16 = 0x2400
const OR: u16 = 0x2800
const CP: u16 = 0x1400
const CPC: u16 = 0x0400
const ANDI: u16 = 0x7000
const ORI: u16 = 0x6000
const SUBI: u16 = 0x5000

#[comptime]
fn one(g: &mut Gen, h: &Header, op: u16, d: u8) {
    emit(g, h, op | (d as u16) << 4, 1)
}

const COM: u16 = 0x9400
const NEG: u16 = 0x9401
const INC: u16 = 0x9403
const LSR: u16 = 0x9406
const ROR: u16 = 0x9407
const DEC: u16 = 0x940A

#[comptime]
fn clr(g: &mut Gen, h: &Header, d: u8) { alu(g, h, EOR, d, d) }

#[comptime]
fn q_word(op: u16, d: u8, q: u8) -> u16 {
    op | ((q as u16 & 0x20) << 8) | ((q as u16 & 0x18) << 7) | (d as u16) << 4 | (q as u16 & 7)
}

// ldd d, Y+q / std Y+q, r; with z: through Z.
#[comptime]
fn ldd(g: &mut Gen, h: &Header, d: u8, q: u8) { emit(g, h, q_word(0x8008, d, q), 2) }

#[comptime]
fn std_(g: &mut Gen, h: &Header, q: u8, r: u8) { emit(g, h, q_word(0x8208, r, q), 2) }

#[comptime]
fn lddz(g: &mut Gen, h: &Header, d: u8, q: u8) { emit(g, h, q_word(0x8000, d, q), 2) }

#[comptime]
fn stdz(g: &mut Gen, h: &Header, q: u8, r: u8) { emit(g, h, q_word(0x8200, r, q), 2) }

// st / ld through X (group 0's pointer) or Z.
#[comptime]
fn st_ptr(g: &mut Gen, h: &Header, x: bool, r: u8) {
    emit(g, h, if x { 0x920C | (r as u16) << 4 } else { 0x8200 | (r as u16) << 4 }, 2)
}

#[comptime]
fn ld_ptr(g: &mut Gen, h: &Header, d: u8, x: bool) {
    emit(g, h, if x { 0x900C | (d as u16) << 4 } else { 0x8000 | (d as u16) << 4 }, 2)
}

#[comptime]
fn adiw(g: &mut Gen, h: &Header, d: u8, k: u8) {
    emit(g, h, 0x9600 | ((k as u16 & 0x30) << 2) | (((d as u16 - 24) / 2) << 4) | (k as u16 & 0xF), 2)
}

#[comptime]
fn sbiw(g: &mut Gen, h: &Header, d: u8, k: u8) {
    emit(g, h, 0x9700 | ((k as u16 & 0x30) << 2) | (((d as u16 - 24) / 2) << 4) | (k as u16 & 0xF), 2)
}

#[comptime]
fn bst(g: &mut Gen, h: &Header, r: u8, b: u8) { emit(g, h, 0xFA00 | (r as u16) << 4 | b as u16, 1) }

#[comptime]
fn bld(g: &mut Gen, h: &Header, r: u8, b: u8) { emit(g, h, 0xF800 | (r as u16) << 4 | b as u16, 1) }

// A skip and the one-word, one-cycle instruction it skips: 2 cycles
// either way.
#[comptime]
fn skip_then(g: &mut Gen, h: &Header, set: bool, r: u8, b: u8, w: u16) {
    emit(g, h, (if set { 0xFE00 } else { 0xFC00 }) | (r as u16) << 4 | b as u16, 1)
    emit(g, h, w, 1)
}

// ---- jumps -------------------------------------------------------------------

pub fn isa_jump_cycles() -> u32 { 2 }

#[comptime]
pub fn isa_jump(g: &mut Gen, h: &Header, lab: u16) {
    fixup(g, h, lab, FX_RJMP)
    emit(g, h, 0xC000, 2)
}

// brbs/brbc s to lab: 1 cycle, 2 taken (the walker counts 1).
#[comptime]
fn br(g: &mut Gen, h: &Header, set: bool, s: u8, lab: u16) {
    fixup(g, h, lab, FX_BR)
    emit(g, h, (if set { 0xF000 } else { 0xF400 }) | s as u16, 1)
}

const SZ: u8 = 1
const SC: u8 = 0
const SN: u8 = 2
const ST: u8 = 6

#[comptime]
pub fn isa_resolve(g: &mut Gen, h: &Header) {
    for i in 0..g.fix.len() {
        let f = g.fix[i]
        let to = g.labs[f.lab as usize] as i32
        let at = f.at as usize
        if f.kind == FX_RJMP {
            let k = to - f.at as i32 - 1
            g.img.code[at] = g.img.code[at] | (k as u16 & 0xFFF)
        } else if f.kind == FX_BR {
            let k = to - f.at as i32 - 1
            if k < -64 || k > 63 {
                fail(h.sp, &engine_msg(h, "'s routine is too long for a branch on AVR (64 words): the cpu engine cannot lower it"))
            }
            g.img.code[at] = g.img.code[at] | ((k as u16 & 0x7F) << 3)
        } else {
            let v = if f.kind == FX_LO { to as u16 & 0xFF } else { to as u16 >> 8 }
            g.img.code[at] = g.img.code[at] | ((v & 0xF0) << 4) | (v & 0xF)
        }
    }
}

// ---- padding -----------------------------------------------------------------

#[comptime]
pub fn isa_pad(g: &mut Gen, h: &Header, n: u32) {
    var left = n
    while left >= 9 {
        var k = left / 3
        if k > 255 {
            k = 255
        }
        // ldi r23, k ; dec r23 ; brne .-4: 1 + 3k - 1
        ldi(g, h, PADR, k as u8)
        one(g, h, DEC, PADR)
        emit(g, h, 0xF7F1, 0)
        g.c += 3 * k - 1 - 1
        left -= 3 * k
    }
    while left >= 2 {
        emit(g, h, 0xC000, 2)     // rjmp .+0
        left -= 2
    }
    if left == 1 {
        emit(g, h, 0x0000, 1)
    }
}

// ---- registers and the state ----------------------------------------------------

#[comptime]
pub fn isa_init(g: &mut Gen, h: &Header) {
    g.free_lo.push(22)
    var r: u8 = 17
    while r >= 2 {
        g.free_lo.push(r)
        r -= 1
    }
    g.labx = [label(g, h), label(g, h), label(g, h), NOLAB]
    for k in 0..h.pins.len() {
        g.mask[k] = take_reg(g, h, h.sp, false, false)
    }
}

#[comptime]
pub fn isa_word_reg(g: &mut Gen, h: &Header, nb: u8, sp: Span) -> u8 {
    take_regs(g, h, sp, nb, false)
}

#[comptime]
pub fn isa_var_reg(g: &mut Gen, h: &Header, v: u8, sp: Span) -> Val {
    let bits = g.vbits[v as usize]
    let n = (bits + 7) / 8
    vreg(take_regs(g, h, sp, if n == 0 { 1 } else { n }, false), if n == 0 { 1 } else { n })
}

#[comptime]
pub fn isa_counter(g: &mut Gen, h: &Header, sp: Span) -> u8 {
    take_reg(g, h, sp, false, true)
}

// A group's pointer: X for group 0, Z for the others (Z is group 1's
// between statements; another group's is loaded for its access and
// group 1's put back).
#[comptime]
fn ptr_in(g: &mut Gen, h: &Header, gr: u8) -> bool {
    if gr == 0 {
        return true
    }
    if gr > 1 {
        ldd(g, h, ZL, S_PTR + gr)
    }
    false
}

#[comptime]
fn ptr_out(g: &mut Gen, h: &Header, gr: u8) {
    if gr > 1 {
        ldd(g, h, ZL, S_PTR + 1)
    }
}

// The resume prefix: Z = group 1's pointer.
#[comptime]
pub fn isa_resume(g: &mut Gen, h: &Header, first: bool) {
    if first {
        isa_jump(g, h, g.labx[1])
        let body = label(g, h)
        place(g, body)
        g.labx[3] = body
        load_z(g, h)
    }
}

#[comptime]
fn load_z(g: &mut Gen, h: &Header) {
    if h.pins.len() > 1 {
        ldd(g, h, ZL, S_PTR + 1)
        clr(g, h, ZH)
    }
}

// Stall: the resume point lab, the status, out by the exit.
#[comptime]
pub fn isa_stall(g: &mut Gen, h: &Header, status: u8, lab: u16) {
    fixup(g, h, lab, FX_LO)
    ldi(g, h, T0, 0)
    std_(g, h, S_RES, T0)
    fixup(g, h, lab, FX_HI)
    ldi(g, h, T0, 0)
    std_(g, h, S_RES + 1, T0)
    ldi(g, h, T1, status)
    isa_jump(g, h, g.labx[0])
}

// The entry: the routine's word address kept, the callee-saved registers
// pushed, Y the state, the interrupts masked (SREG kept), X, the masks and
// the kept registers loaded, and a jump to the resume point.
#[comptime]
pub fn isa_entry(g: &mut Gen, h: &Header) {
    var nsave: u32 = 0
    for r in 2..18 {
        if (g.used & (1 << r)) != 0 {
            emit(g, h, 0x920F | (r as u16) << 4, 2)    // push
            nsave += 1
        }
    }
    emit(g, h, 0x920F | (YL as u16) << 4, 2)
    emit(g, h, 0x920F | (YH as u16) << 4, 2)
    movw(g, h, YL, 24)
    movw(g, h, 24, ZL)
    emit(g, h, 0xB000 | ((SREG_IO as u16 & 0x30) << 5) | (0 as u16) << 4 | (SREG_IO as u16 & 0xF), 1)
    std_(g, h, S_SREG, 0)
    emit(g, h, 0x94F8, 1)     // cli
    if h.pins.len() > 0 {
        ldd(g, h, XL, S_PTR)
        clr(g, h, XH)
    }
    for k in 0..h.pins.len() {
        ldd(g, h, g.mask[k], S_MASK + k as u8)
    }
    for k in 0..g.togs.len() {
        tog_compute(g, h, k)
    }
    if g.persist.len() > 0 {
        regs_ptr(g, h)
        for k in 0..g.persist.len() {
            emit(g, h, 0x9001 | (g.persist[k] as u16) << 4, 2)   // ld r, Z+
        }
    }
    if g.persist.len() as u8 > REGS_MAX - (if g.isr { S_IREGS - S_REGS } else { 0 }) {
        fail(h.sp, &engine_msg(h, if g.isr { " keeps more registers than the cpu engine's state holds on AVR in isr mode (19 bytes)" } else { " keeps more registers than the cpu engine's state holds on AVR (24 bytes)" }))
    }
    g.img.regs = g.persist.len() as u8
    g.img.stack = (nsave + 2) as u8
    ldd(g, h, ZL, S_RES)
    ldd(g, h, ZH, S_RES + 1)
    alu(g, h, ADD, ZL, 24)
    alu(g, h, ADC, ZH, 25)
    load_z_keep(g, h)
    emit(g, h, 0x9409, 2)     // ijmp
}

// Z = the kept registers in the state: S_REGS, S_IREGS in isr mode
// (past adiw's 63: subi/sbci, as many cycles).
#[comptime]
fn regs_ptr(g: &mut Gen, h: &Header) {
    movw(g, h, ZL, YL)
    if g.isr {
        imm(g, h, SUBI, ZL, (256 - S_IREGS as u32) as u8)
        imm(g, h, 0x4000, ZH, 0xFF)    // sbci ZH, 0xFF: + the carry
    } else {
        adiw(g, h, ZL, S_REGS)
    }
}

// Z holds the resume target here; group 1's pointer is loaded at each
// resume point's code that needs it (load_z), so nothing is kept.
#[comptime]
fn load_z_keep(g: &mut Gen, h: &Header) {}

// The exit: the kept registers stored, SREG back, the status returned.
#[comptime]
pub fn isa_exit(g: &mut Gen, h: &Header) {
    place(g, g.labx[0])
    if g.persist.len() > 0 {
        regs_ptr(g, h)
        for k in 0..g.persist.len() {
            emit(g, h, 0x9201 | (g.persist[k] as u16) << 4, 2)   // st Z+, r
        }
    }
    std_(g, h, S_STATUS, T1)
    ldd(g, h, 0, S_SREG)
    emit(g, h, 0xB800 | ((SREG_IO as u16 & 0x30) << 5) | (0 as u16) << 4 | (SREG_IO as u16 & 0xF), 1)
    mov(g, h, 24, T1)
    emit(g, h, 0x900F | (YH as u16) << 4, 2)    // pop
    emit(g, h, 0x900F | (YL as u16) << 4, 2)
    var r: u8 = 17
    while r >= 2 {
        if (g.used & (1 << r)) != 0 {
            emit(g, h, 0x900F | (r as u16) << 4, 2)
        }
        r -= 1
    }
    emit(g, h, 0x9508, 4)     // ret
    // the start: counters, out words, the driven pins low, then the body
    place(g, g.labx[1])
    for k in 0..g.inits.len() {
        let v = g.inits[k]
        ldi(g, h, T0, (v >> 8) as u8)
        mov(g, h, (v & 0xFF) as u8, T0)
    }
    for k in 0..4 {
        if g.st[k].reg != NONE && h.streams[k].dir == Dir.Out {
            for i in 0..g.st[k].nb {
                clr(g, h, g.st[k].reg + i)
            }
        }
    }
    for k in 0..h.pins.len() {
        if (g.img.drive & (1 << k)) != 0 {
            // PORTx (PINx + 2) &= ~mask, DDRx (PINx + 1) |= mask
            ldd(g, h, ZL, S_PTR + k as u8)
            clr(g, h, ZH)
            lddz(g, h, T0, 2)
            mov(g, h, T1, g.mask[k])
            one(g, h, COM, T1)
            alu(g, h, AND, T0, T1)
            stdz(g, h, 2, T0)
            lddz(g, h, T0, 1)
            alu(g, h, OR, T0, g.mask[k])
            stdz(g, h, 1, T0)
        }
    }
    isa_stall(g, h, ST_FRESH, g.labx[3])
}

// ---- streams -----------------------------------------------------------------

// Where bit `off` of in stream s's register is: (register, bit).
#[comptime]
fn bit_at(g: &Gen, s: u8, off: u8) -> (u8, u8) {
    let t = &g.st[s as usize]
    let p = if t.left { t.nb * 8 - 1 - off } else { off }
    (t.reg + p / 8, p % 8)
}

#[comptime]
pub fn isa_shift(g: &mut Gen, h: &Header, s: u8, n: u8, sp: Span) {
    pins_off_stream(g, h, s, sp)
    let t = g.st[s as usize]
    var left = n
    while left >= 8 {
        // a byte at a time
        if t.left {
            var i = t.nb - 1
            while i > 0 {
                mov(g, h, t.reg + i, t.reg + i - 1)
                i -= 1
            }
            clr(g, h, t.reg)
        } else {
            for i in 0..t.nb - 1 {
                mov(g, h, t.reg + i, t.reg + i + 1)
            }
            clr(g, h, t.reg + t.nb - 1)
        }
        left -= 8
    }
    while left > 0 {
        if t.left {
            alu(g, h, ADD, t.reg, t.reg)
            for i in 1..t.nb {
                alu(g, h, ADC, t.reg + i, t.reg + i)
            }
        } else {
            one(g, h, LSR, t.reg + t.nb - 1)
            var i = t.nb - 1
            while i > 0 {
                one(g, h, ROR, t.reg + i - 1)
                i -= 1
            }
        }
        left -= 1
    }
}

// The pull of a word of in stream s at lab (which the stall retries): the
// FIFO's oldest word into the register.
#[comptime]
pub fn isa_pull(g: &mut Gen, h: &Header, s: u8, lab: u16) {
    isa_pull_ool(g, h, s, lab, NOLAB)
}

// The pull, its stall at ool when that is a label (out of line: the way
// on is then straight code, the branch not taken).
#[comptime]
pub fn isa_pull_ool(g: &mut Gen, h: &Header, s: u8, lab: u16, ool: u16) {
    pins_off_stream(g, h, s, h.sp)
    let have = label(g, h)
    ldd(g, h, T0, S_TAIL)
    ldd(g, h, T1, S_HEAD)
    alu(g, h, CP, T0, T1)
    if ool == NOLAB {
        br(g, h, false, SZ, have)
        isa_stall(g, h, ST_IN, lab)
    } else {
        br(g, h, true, SZ, ool)
    }
    place(g, have)
    movw(g, h, ZL, YL)
    adiw(g, h, ZL, S_RING)
    alu(g, h, ADD, T0, T0)
    alu(g, h, ADD, T0, T0)
    alu(g, h, ADD, ZL, T0)
    alu(g, h, ADC, ZH, 1)
    let t = g.st[s as usize]
    for i in 0..t.nb {
        lddz(g, h, t.reg + i, if t.left { 4 - t.nb + i } else { i })
    }
    ldd(g, h, T0, S_TAIL)
    one(g, h, INC, T0)
    imm(g, h, ANDI, T0, DEPTH - 1)
    std_(g, h, S_TAIL, T0)
    load_z(g, h)
}

// The word of out stream s to the FIFO at lab (retried when full).
#[comptime]
pub fn isa_push_word(g: &mut Gen, h: &Header, s: u8, lab: u16) {
    isa_push_word_ool(g, h, s, lab, NOLAB)
}

#[comptime]
pub fn isa_push_word_ool(g: &mut Gen, h: &Header, s: u8, lab: u16, ool: u16) {
    let room = label(g, h)
    ldd(g, h, T0, S_OHEAD)
    mov(g, h, T1, T0)
    one(g, h, INC, T1)
    imm(g, h, ANDI, T1, DEPTH - 1)
    ldd(g, h, PADR, S_OTAIL)
    alu(g, h, CP, T1, PADR)
    if ool == NOLAB {
        br(g, h, false, SZ, room)
        isa_stall(g, h, ST_OUT, lab)
    } else {
        br(g, h, true, SZ, ool)
    }
    place(g, room)
    movw(g, h, ZL, YL)
    adiw(g, h, ZL, S_ORING)
    alu(g, h, ADD, T0, T0)
    alu(g, h, ADD, T0, T0)
    alu(g, h, ADD, ZL, T0)
    alu(g, h, ADC, ZH, 1)
    let t = g.st[s as usize]
    for i in 0..4 {
        stdz(g, h, i, if i < t.nb { t.reg + i } else { 1 })
    }
    ldd(g, h, T0, S_OHEAD)
    one(g, h, INC, T0)
    imm(g, h, ANDI, T0, DEPTH - 1)
    std_(g, h, S_OHEAD, T0)
    for i in 0..t.nb {
        clr(g, h, t.reg + i)
    }
    load_z(g, h)
}

// A word loop's pass counter: decrement, and to lab when it reaches 0.
#[comptime]
pub fn isa_count_down(g: &mut Gen, h: &Header, cnt: u8, lab: u16) {
    one(g, h, DEC, cnt)
    br(g, h, true, SZ, lab)
}

// The out-of-line pull or push of a word loop, its counter reloaded, back.
#[comptime]
pub fn isa_tail(g: &mut Gen, h: &Header, b: &Body, t: Tail) {
    place(g, t.lab)
    if t.out {
        isa_push_word(g, h, t.s, t.lab)
    } else {
        isa_pull(g, h, t.s, t.lab)
    }
    isa_reload(g, h, t)
    isa_jump(g, h, t.back)
}

// A word loop's pass counter, reloaded after its pull or push.
#[comptime]
pub fn isa_reload(g: &mut Gen, h: &Header, t: Tail) {
    ldi(g, h, T0, t.passes)
    mov(g, h, g.st[t.s as usize].cnt, T0)
}

// Room for n bits in out stream s's register: shifted by n.
#[comptime]
pub fn isa_make_room(g: &mut Gen, h: &Header, s: u8, n: u8, sp: Span) {
    let t = g.st[s as usize]
    for _ in 0..n {
        if t.left {
            alu(g, h, ADD, t.reg, t.reg)
            for i in 1..t.nb {
                alu(g, h, ADC, t.reg + i, t.reg + i)
            }
        } else {
            one(g, h, LSR, t.reg + t.nb - 1)
            var i = t.nb - 1
            while i > 0 {
                one(g, h, ROR, t.reg + i - 1)
                i -= 1
            }
        }
    }
    g.room[s as usize] = n
}

// v's low n bits into out stream s's register, at the pass's offset.
#[comptime]
pub fn isa_put_bits(g: &mut Gen, h: &Header, s: u8, v: Val, n: u8, sp: Span) {
    var k = g.room[s as usize]
    var rel = g.st[s as usize].rel
    if k == 0 {
        isa_make_room(g, h, s, n, sp)
        g.room[s as usize] = 0
        k = n
        rel = 0
    }
    let t = g.st[s as usize]
    for i in 0..n {
        // bit i of v (the last pushed lowest for left streams)
        let q = if t.left { k - n - rel + i } else { t.count - k + rel + i }
        let dst = t.reg + q / 8
        let db = q % 8
        if v.kind == VK_CONST {
            if (v.c >> i) & 1 != 0 {
                emit(g, h, 0x9468, 1)    // set
                bld(g, h, dst, db)
            }
        } else {
            let (r, b) = src_bit(g, v, i)
            bst(g, h, r, b)
            bld(g, h, dst, db)
        }
    }
}

// Bit i of a value: (register, bit). A stream's next(n) is a number of n
// bits whose first bit taken is its top bit when the stream shifts left
// (its word's top bits, as PIO's OUT of a left-shifting OSR gives them)
// and its bit 0 when it shifts right.
#[comptime]
fn src_bit(g: &Gen, v: Val, i: u8) -> (u8, u8) {
    if v.kind == VK_BITS {
        if g.st[v.s as usize].left {
            bit_at(g, v.s, v.off + v.n - 1 - i)
        } else {
            bit_at(g, v.s, v.off + i)
        }
    } else {
        (v.reg + i / 8, i % 8)
    }
}

// ---- values ------------------------------------------------------------------

#[comptime]
pub fn isa_move(g: &mut Gen, h: &Header, d: Val, x: Val, sp: Span) {
    pins_off_reg(g, h, d, sp)
    if x.kind == VK_CONST {
        for i in 0..d.n {
            let byte = ((x.c >> (8 * i)) & 0xFF) as u8
            if byte == 0 {
                clr(g, h, d.reg + i)
            } else {
                ldi(g, h, T0, byte)
                mov(g, h, d.reg + i, T0)
            }
        }
    } else if x.kind == VK_REG {
        for i in 0..d.n {
            if i < x.n {
                mov(g, h, d.reg + i, x.reg + i)
            } else {
                clr(g, h, d.reg + i)
            }
        }
    } else if x.kind == VK_BITS {
        for i in 0..d.n {
            clr(g, h, d.reg + i)
        }
        for i in 0..x.n {
            let (r, b) = src_bit(g, x, i)
            bst(g, h, r, b)
            bld(g, h, d.reg + i / 8, i % 8)
        }
    }
}

// x into the expression register (4 bytes, zero-extended).
#[comptime]
fn to_ex(g: &mut Gen, h: &Header, x: Val, sp: Span) -> Val {
    let d = vreg(EXR, 4)
    if x.kind == VK_REG && x.reg == EXR {
        return d
    }
    isa_move(g, h, d, x, sp)
    d
}

#[comptime]
fn need_simple(g: &Gen, h: &Header, y: Val, sp: Span) {
    if y.kind == VK_REG && y.reg == EXR {
        fail(sp, &engine_msg(h, ": the cpu engine computes an expression from the left, one operation at a time; give the right side of this one its own variable"))
    }
}

#[comptime]
pub fn isa_unary(g: &mut Gen, h: &Header, op: Un, x: Val, sp: Span) -> Val {
    if x.kind == VK_CONST {
        return vconst(match op { Un.Not => if x.c == 0 { 1 } else { 0 }, Un.Inv => ~x.c, Un.Neg => 0 - x.c })
    }
    let d = to_ex(g, h, x, sp)
    match op {
        Un.Inv => {
            for i in 0..4 {
                one(g, h, COM, EXR + i)
            }
        }
        Un.Neg => {
            for i in 0..4 {
                one(g, h, COM, EXR + i)
            }
            imm(g, h, SUBI, EXR, 0xFF)
            for i in 1..4 {
                imm(g, h, 0x4000, EXR + i, 0xFF)    // sbci 0xFF: + carry
            }
        }
        Un.Not => {
            alu(g, h, OR, EXR, EXR + 1)
            alu(g, h, OR, EXR, EXR + 2)
            alu(g, h, OR, EXR, EXR + 3)
            clr(g, h, EXR + 1)
            clr(g, h, EXR + 2)
            clr(g, h, EXR + 3)
            // EXR = (EXR == 0): cp r1, EXR sets C when EXR > 0
            alu(g, h, CP, 1, EXR)
            clr(g, h, EXR)
            alu(g, h, ADC, EXR, 1)
            imm(g, h, 0x7000 | 0, EXR, 0)
            ldi(g, h, T0, 1)
            alu(g, h, EOR, EXR, T0)
        }
    }
    d
}

#[comptime]
pub fn isa_binary(g: &mut Gen, h: &Header, op: Bin, x: Val, y: Val, sp: Span) -> Val {
    if x.kind == VK_CONST && y.kind == VK_CONST {
        return vconst(match op {
            Bin.Add => x.c + y.c, Bin.Sub => x.c - y.c, Bin.And => x.c & y.c, Bin.Or => x.c | y.c,
            Bin.Xor => x.c ^ y.c, Bin.Shl => if y.c >= 32 { 0 } else { x.c << y.c },
            Bin.Shr => if y.c >= 32 { 0 } else { x.c >> y.c },
            Bin.Eq => if x.c == y.c { 1 } else { 0 }, Bin.Ne => if x.c != y.c { 1 } else { 0 },
        })
    }
    need_simple(g, h, y, sp)
    if (op == Bin.Shl || op == Bin.Shr) && y.kind != VK_CONST {
        fail(sp, &engine_msg(h, ": the cpu engine shifts by a constant"))
    }
    let d = to_ex(g, h, x, sp)
    if op == Bin.Shl || op == Bin.Shr {
        var n = y.c
        if n > 32 {
            n = 32
        }
        for _ in 0..n {
            if op == Bin.Shl {
                alu(g, h, ADD, EXR, EXR)
                for i in 1..4 {
                    alu(g, h, ADC, EXR + i, EXR + i)
                }
            } else {
                one(g, h, LSR, EXR + 3)
                one(g, h, ROR, EXR + 2)
                one(g, h, ROR, EXR + 1)
                one(g, h, ROR, EXR)
            }
        }
        return d
    }
    // the right operand's bytes, through T0 when it is not in a register
    for i in 0..4 {
        let r = operand_byte(g, h, y, i, sp)
        let opc = match op {
            Bin.Add => if i == 0 { ADD } else { ADC },
            Bin.Sub => if i == 0 { SUB } else { SBC },
            Bin.And => AND,
            Bin.Or => OR,
            Bin.Xor => EOR,
            _ => if i == 0 { CP } else { CPC },
        }
        alu(g, h, opc, EXR + i, r)
    }
    if op == Bin.Eq || op == Bin.Ne {
        // Z: equal
        // ldi T0, eq ; breq .+2 ; ldi T0, ne: 2 cycles either way after the first
        ldi(g, h, T0, if op == Bin.Eq { 1 } else { 0 })
        emit(g, h, 0xF009, 1)
        ldi(g, h, T0, if op == Bin.Eq { 0 } else { 1 })
        mov(g, h, EXR, T0)
        clr(g, h, EXR + 1)
        clr(g, h, EXR + 2)
        clr(g, h, EXR + 3)
    }
    d
}

// Byte i of an operand in a register: its own, r1 past its width, or a
// constant's in T0; a stream's bits are copied to T0 first.
#[comptime]
fn operand_byte(g: &mut Gen, h: &Header, y: Val, i: u8, sp: Span) -> u8 {
    if y.kind == VK_REG {
        return if i < y.n { y.reg + i } else { 1 }
    }
    if y.kind == VK_CONST {
        let byte = ((y.c >> (8 * i)) & 0xFF) as u8
        if byte == 0 {
            return 1
        }
        ldi(g, h, T0, byte)
        return T0
    }
    // a stream's bits
    clr(g, h, T0)
    for k in 0..8 {
        let bitn = 8 * i + k
        if bitn < y.n {
            let (r, b) = src_bit(g, y, bitn)
            bst(g, h, r, b)
            bld(g, h, T0, k)
        }
    }
    T0
}

// ---- pins --------------------------------------------------------------------

// The register that toggles group gr from value a to value c: the mask
// for a 1-pin group, else (a ^ c) << the group's first bit, computed at
// the entry from the mask.
#[comptime]
fn tog_reg(g: &mut Gen, h: &Header, gr: u8, x: u32, sp: Span) -> u8 {
    let ones = ((1 as u32) << h.pins[gr as usize].count) - 1
    if x & ones == ones {
        return g.mask[gr as usize]
    }
    let key = (gr as u32) << 16 | x
    for k in 0..g.togs.len() {
        if g.togs[k] == key {
            return g.togr[k]
        }
    }
    if g.togs.len() == 8 {
        fail(sp, &engine_msg(h, " writes more than 8 different constants to its pin groups on the cpu engine"))
    }
    let r = take_reg(g, h, sp, false, false)
    g.togs.push(key)
    g.togr.push(r)
    r
}

// At the entry: togr[k] = x << (the group's first bit): the mask's lowest
// bit, shifted to x's bits. Through r23 (PADR): r24:r25 hold the
// routine's address there, for the jump to its resume point.
#[comptime]
fn tog_compute(g: &mut Gen, h: &Header, k: usize) {
    let gr = (g.togs[k] >> 16) as usize
    let x = g.togs[k] & 0xFFFF
    let r = g.togr[k]
    // PADR = mask & -mask
    mov(g, h, PADR, g.mask[gr])
    one(g, h, NEG, PADR)
    alu(g, h, AND, PADR, g.mask[gr])
    clr(g, h, r)
    var top: u32 = 0
    for i in 0..8 {
        if (x >> i) & 1 != 0 {
            top = i
        }
    }
    for i in 0..top + 1 {
        if (x >> i) & 1 != 0 {
            alu(g, h, OR, r, PADR)
        }
        if i < top {
            alu(g, h, ADD, PADR, PADR)
        }
    }
}

// Before a register a pin's value refers to is written: that pin's value
// copied into its cur register (state D).
#[comptime]
fn pins_off_stream(g: &mut Gen, h: &Header, s: u8, sp: Span) {
    for k in 0..h.pins.len() {
        if g.pk[k] == PK_V && g.pvl[k].kind == VK_BITS && g.pvl[k].s == s {
            to_d(g, h, k as u8, sp)
        }
    }
}

#[comptime]
fn pins_off_reg(g: &mut Gen, h: &Header, d: Val, sp: Span) {
    for k in 0..h.pins.len() {
        if g.pk[k] == PK_V && g.pvl[k].kind == VK_REG && g.pvl[k].reg >= d.reg && g.pvl[k].reg < d.reg + d.n {
            to_d(g, h, k as u8, sp)
        }
    }
}

// Group gr's state to D: cur holds its value (bits in place).
#[comptime]
pub fn to_d(g: &mut Gen, h: &Header, gr: u8, sp: Span) {
    let k = gr as usize
    if g.pk[k] == PK_D {
        return
    }
    if g.cur[k] == NONE {
        g.cur[k] = take_reg(g, h, sp, false, true)
    }
    let cur = g.cur[k]
    if g.pk[k] == PK_K {
        if g.pv[k] == 0 {
            clr(g, h, cur)
        } else {
            mov(g, h, cur, tog_reg(g, h, gr, g.pv[k], sp))
        }
    } else if g.pk[k] == PK_V {
        let (r, b) = src_bit(g, g.pvl[k], 0)
        mov(g, h, cur, g.mask[k])
        skip_then(g, h, true, r, b, rr(EOR, cur, cur))   // sbrs: clear when 0
    } else {
        // PORTx, PINx + 2: what the group drives
        let x = ptr_in(g, h, gr)
        if x {
            adiw(g, h, XL, 2)
            ld_ptr(g, h, cur, true)
            sbiw(g, h, XL, 2)
        } else {
            lddz(g, h, cur, 2)
        }
        ptr_out(g, h, gr)
        alu(g, h, AND, cur, g.mask[k])
    }
    g.pk[k] = PK_D
}

// Group gr = v: the toggle computed, then (the event) stored to PINx.
#[comptime]
pub fn isa_pin_write(g: &mut Gen, h: &Header, b: &Body, gr: u8, v: Val, sp: Span) {
    let k = gr as usize
    let ones = ((1 as u32) << h.pins[k].count) - 1
    if g.pk[k] == PK_U || (g.pk[k] == PK_V && v.kind != VK_CONST) {
        to_d(g, h, gr, sp)
    }
    var t: u8 = T0
    if v.kind == VK_CONST {
        let nv = v.c & ones
        if g.pk[k] == PK_K {
            if g.pv[k] == nv {
                return
            }
            t = tog_reg(g, h, gr, g.pv[k] ^ nv, sp)
        } else if g.pk[k] == PK_V {
            let (r, bt) = src_bit(g, g.pvl[k], 0)
            mov(g, h, T0, g.mask[k])
            skip_then(g, h, nv == 0, r, bt, rr(EOR, T0, T0))
        } else {
            if nv != 0 {
                mov(g, h, T0, g.cur[k])
                alu(g, h, EOR, T0, tog_reg(g, h, gr, nv, sp))
            } else {
                t = g.cur[k]
            }
        }
    } else {
        let (r, bt) = src_bit(g, v, 0)
        if g.pk[k] == PK_K {
            mov(g, h, T0, g.mask[k])
            skip_then(g, h, g.pv[k] == 0, r, bt, rr(EOR, T0, T0))
        } else {
            // D: n = the new value in place, the toggle cur ^ n
            mov(g, h, T1, g.mask[k])
            skip_then(g, h, true, r, bt, rr(EOR, T1, T1))
            mov(g, h, T0, g.cur[k])
            alu(g, h, EOR, T0, T1)
        }
    }
    let x = ptr_in(g, h, gr)
    pin_event(g, h, b, sp, "the pin write", false)
    st_ptr(g, h, x, t)
    ptr_out(g, h, gr)
    if v.kind == VK_CONST {
        // cur goes stale: to_d sets it again from the constant
        g.pk[k] = PK_K
        g.pv[k] = v.c & ones
    } else if g.pk[k] == PK_D {
        mov(g, h, g.cur[k], T1)
    } else {
        g.pk[k] = PK_V
        g.pvl[k] = v
    }
}

// Group gr, of several pins, = v, a computed value: its low bits put in
// place bit by bit from the group's first pin up (L, the mask's lowest
// bit, a register the entry computes; 3 cycles a pin, either value), the
// toggle against what the group holds (cur), stored to PINx (the event).
#[comptime]
pub fn isa_pin_write_wide(g: &mut Gen, h: &Header, b: &Body, gr: u8, v: Val, sp: Span) {
    let k = gr as usize
    let count = h.pins[k].count
    to_d(g, h, gr, sp)
    let low = tog_reg(g, h, gr, 1, sp)
    clr(g, h, T0)
    mov(g, h, PADR, low)
    for i in 0..count {
        if v.kind == VK_BITS || i < 8 * v.n {
            let (r, bt) = src_bit(g, v, i)
            skip_then(g, h, false, r, bt, rr(OR, T0, PADR))   // sbrc: or when the bit is set
        }
        if i + 1 < count {
            alu(g, h, ADD, PADR, PADR)
        }
    }
    alu(g, h, EOR, T0, g.cur[k])
    let x = ptr_in(g, h, gr)
    pin_event(g, h, b, sp, "the pin write", false)
    st_ptr(g, h, x, T0)
    ptr_out(g, h, gr)
    alu(g, h, EOR, g.cur[k], T0)     // cur = the new value
    g.pk[k] = PK_D
}

// A group of several pins read (the event: the load) as a number, its
// first pin bit 0: each pin from the top tested against a bit walked down
// from the mask's top one, its carry rotated in (5 cycles a pin, either
// level), into the group's own read register.
#[comptime]
fn pin_read_wide(g: &mut Gen, h: &Header, b: &Body, gr: u8, sp: Span) -> Val {
    let k = gr as usize
    let count = h.pins[k].count
    if g.rd[k] == NONE {
        g.rd[k] = take_reg(g, h, sp, false, false)
    }
    let rd = g.rd[k]
    let top = tog_reg(g, h, gr, (1 as u32) << (count - 1), sp)
    let x = ptr_in(g, h, gr)
    pin_event(g, h, b, sp, "the pin read", true)
    ld_ptr(g, h, T1, x)
    ptr_out(g, h, gr)
    clr(g, h, rd)
    mov(g, h, PADR, top)
    for i in 0..count {
        mov(g, h, T0, T1)
        alu(g, h, AND, T0, PADR)
        alu(g, h, CP, 1, T0)          // C: the pin is high
        alu(g, h, ADC, rd, rd)        // rol
        if i + 1 < count {
            one(g, h, LSR, PADR)
        }
    }
    vreg(rd, 1)
}

// A 1-pin group's level (the event: the load), as 0 or 1.
#[comptime]
pub fn isa_pin_read(g: &mut Gen, h: &Header, b: &Body, gr: u8, sp: Span) -> Val {
    let k = gr as usize
    if h.pins[k].count != 1 {
        return pin_read_wide(g, h, b, gr, sp)
    }
    let x = ptr_in(g, h, gr)
    pin_event(g, h, b, sp, "the pin read", true)
    ld_ptr(g, h, T1, x)
    ptr_out(g, h, gr)
    alu(g, h, AND, T1, g.mask[k])
    alu(g, h, CP, 1, T1)      // C: the pin is high
    clr(g, h, T1)
    alu(g, h, ADC, T1, 1)
    vreg(T1, 1)
}

#[comptime]
pub fn isa_wait_pin(g: &mut Gen, h: &Header, gr: u8, level: bool, sp: Span) {
    let k = gr as usize
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    load_z(g, h)
    let x = ptr_in(g, h, gr)
    ld_ptr(g, h, T1, x)
    ptr_out(g, h, gr)
    alu(g, h, AND, T1, g.mask[k])
    br(g, h, !level, SZ, go)     // level 1: on when not zero
    // not yet: spin, unless the CPU has words to take from the out FIFO
    if g.img.outs == NONE {
        isa_jump(g, h, chk)
    } else {
        ldd(g, h, T0, S_OHEAD)
        ldd(g, h, T1, S_OTAIL)
        alu(g, h, CP, T0, T1)
        br(g, h, true, SZ, chk)
        isa_stall(g, h, ST_PIN, chk)
    }
    place(g, go)
}

// ---- conditions and loops ------------------------------------------------------

pub struct Cond {
    pub set: bool,    // the branch to the else part: taken when the flag is (set)
    pub flag: u8,
}

#[comptime]
pub fn isa_cond(g: &mut Gen, h: &Header, b: &Body, c: u16, sp: Span) -> Cond {
    let n0 = g.nevt
    var neg = false
    var e = c
    // !x
    if let E.Unary(Un.Not, a) = b.exprs[e as usize].e {
        neg = true
        e = a
    }
    // x == k, x != k, x == y
    if let E.Binary(op, l, r) = b.exprs[e as usize].e {
        if op == Bin.Eq || op == Bin.Ne {
            let x = value(g, h, b, l, sp)
            let y = value(g, h, b, r, sp)
            let one = x.kind == VK_BITS || (x.kind == VK_REG && x.reg == T1)
            if one && y.kind == VK_CONST && y.c < 2 {
                if g.nevt == n0 && !g.lag_set {
                    at_time(g, h, b, sp, "the if's test")
                }
                let (rr_, bt) = src_bit(g, x, 0)
                bst(g, h, rr_, bt)
                let want_eq = (op == Bin.Eq) != neg
                return Cond { set: if want_eq { y.c == 0 } else { y.c == 1 }, flag: ST }
            }
            if g.nevt == n0 && !g.lag_set {
                at_time(g, h, b, sp, "the if's test")
            }
            let d = to_ex(g, h, x, sp)
            for i in 0..4 {
                let rb = operand_byte(g, h, y, i, sp)
                alu(g, h, if i == 0 { CP } else { CPC }, EXR + i, rb)
            }
            // true when equal (Eq): to the else part when Z is clear
            let eq = op == Bin.Eq
            return Cond { set: (eq == neg), flag: SZ }
        }
    }
    let x = value(g, h, b, e, sp)
    if g.nevt == n0 && !g.lag_set {
        at_time(g, h, b, sp, "the if's test")
    }
    if x.kind == VK_BITS || (x.kind == VK_REG && x.n == 1 && x.reg == T1) {
        let (r, bt) = src_bit(g, x, 0)
        bst(g, h, r, bt)
        return Cond { set: neg, flag: ST }
    }
    let d = to_ex(g, h, x, sp)
    alu(g, h, OR, EXR, EXR + 1)
    alu(g, h, OR, EXR, EXR + 2)
    alu(g, h, OR, EXR, EXR + 3)
    // true when nonzero: to the else part when Z is set
    Cond { set: !neg, flag: SZ }
}

#[comptime]
pub fn isa_branch_false(g: &mut Gen, h: &Header, c: Cond, lab: u16) {
    br(g, h, c.set, c.flag, lab)
}

pub fn isa_branch_taken_extra() -> u32 { 1 }

#[comptime]
pub fn isa_set_counter(g: &mut Gen, h: &Header, cnt: u8, n: u32, sp: Span) {
    if n > 255 {
        fail(sp, &engine_msg(h, ": the cpu engine counts a loop to 255 on AVR"))
    }
    ldi(g, h, T0, n as u8)
    mov(g, h, cnt, T0)
}

// dec ; brne head: 3 cycles back, 2 out.
pub fn isa_loop_cycles() -> u32 { 3 }
pub fn isa_loop_exit_saving() -> u32 { 1 }

#[comptime]
pub fn isa_loop(g: &mut Gen, h: &Header, cnt: u8, head: u16) {
    one(g, h, DEC, cnt)
    br(g, h, false, SZ, head)
    g.c += 1
}

// ---- irq -----------------------------------------------------------------------

#[comptime]
pub fn isa_irq(g: &mut Gen, h: &Header, op: IrqOp, n: u8, sp: Span) {
    ldd(g, h, T0, S_FLAGS)
    if op == IrqOp.Clear {
        imm(g, h, ANDI, T0, ~((1 as u8) << n))
    } else {
        imm(g, h, ORI, T0, (1 as u8) << n)
    }
    std_(g, h, S_FLAGS, T0)
    if op == IrqOp.Wait {
        let chk = label(g, h)
        let go = label(g, h)
        place(g, chk)
        load_z(g, h)
        ldd(g, h, T0, S_FLAGS)
        bst(g, h, T0, n)
        br(g, h, false, ST, go)
        isa_stall(g, h, ST_IRQ, chk)
        place(g, go)
    }
}

// (Thumb's SIO cost; AVR's I/O takes the instruction's own cycles.)
#[comptime]
pub fn io_cost() -> u8 { 0 }

// ---- isr mode (isr.mt) -------------------------------------------------------------

// The family's round trip from a step's stall to the first instruction of
// the next step's resume point, when the compare is due at once: the exit,
// the runtime's scheduling and the return from the interrupt, then the
// interrupt (response, vector, the handler's prologue, the runtime) and
// the routine's entry. Measured on the simulator (docs/program.md
// §17.11.4) and rounded up: a pad this long or longer is a yield.
pub fn isa_yield_min() -> u32 { 700 }

// The isr-mode minimum gap between two pin events: the round trip, the
// step's own code (up to 64 cycles) and an allowance of 160 cycles for the
// other interrupts that may delay a step (the micro executor's tick takes
// under 80).
pub fn isa_isr_min() -> u32 { isa_yield_min() + 64 + isa_isr_allow() }
pub fn isa_isr_allow() -> u32 { 160 }

pub fn isa_slot_cycles() -> u32 { 3 }

// A resume point's own code: group 1's pointer into Z.
#[comptime]
pub fn isa_resume_cycles(h: &Header) -> u32 { if h.pins.len() > 1 { 3 } else { 0 } }

#[comptime]
pub fn isa_after_resume(g: &mut Gen, h: &Header) { load_z(g, h) }

// slot = v: ldi r24, v ; std Y+slot, r24.
#[comptime]
pub fn isa_set_slot(g: &mut Gen, h: &Header, slot: u8, v: u8) {
    ldi(g, h, T0, v)
    std_(g, h, S_SLOT + slot, T0)
}

// The timer's count into RAW: lds r24, count ; lds r25, count + 1 (the
// low byte first, which latches the high one) ; std, std. An 8-bit count
// (the ATtiny85's Timer1) has no high byte: clr r25 ; nop, as many cycles.
#[comptime]
pub fn isa_timer_read(g: &mut Gen, h: &Header) {
    let a = CPU_TIMER_COUNT as u16
    emit(g, h, 0x9000 | (T0 as u16) << 4, 0)
    emit(g, h, a, 2)
    if CPU_TIMER_BITS == 8 {
        clr(g, h, T1)
        emit(g, h, 0x0000, 1)
    } else {
        emit(g, h, 0x9000 | (T1 as u16) << 4, 0)
        emit(g, h, a + 1, 2)
    }
    std_(g, h, S_RAW, T0)
    std_(g, h, S_RAW + 1, T1)
}

// Cycles from the count's sampling to the end of isr_region's code (the
// read, then REGF's slot): the region's cycle 0 is that long after it.
pub fn isa_timer_read_after() -> u32 { 2 + 2 + 2 + 3 }

// A wait on a pin in isr mode: looked at from the timer every poll (entry
// k, from the step's own compare) until it holds.
#[comptime]
pub fn isa_wait_pin_isr(g: &mut Gen, h: &Header, gr: u8, level: bool, k: u8, sp: Span) {
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    load_z(g, h)
    let x = ptr_in(g, h, gr)
    ld_ptr(g, h, T1, x)
    ptr_out(g, h, gr)
    alu(g, h, AND, T1, g.mask[gr as usize])
    br(g, h, !level, SZ, go)
    isa_set_slot(g, h, SL_NEXT, k)
    isa_stall(g, h, ST_TIME, chk)
    place(g, go)
}

// wait irq n: in isr mode looked at from the timer every poll (entry k,
// from the step's own compare) until flag n is set (by another program in
// isr mode, or the CPU's irq_set), which it then clears; as a burst (k
// NONE) a stall (ST_IRQ) until the flags change.
#[comptime]
pub fn isa_wait_irq(g: &mut Gen, h: &Header, n: u8, k: u8, sp: Span) {
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    load_z(g, h)
    ldd(g, h, T0, S_FLAGS)
    bst(g, h, T0, n)
    br(g, h, true, ST, go)
    if k == NONE {
        isa_stall(g, h, ST_IRQ, chk)
    } else {
        isa_set_slot(g, h, SL_NEXT, k)
        isa_stall(g, h, ST_TIME, chk)
    }
    place(g, go)
    imm(g, h, ANDI, T0, ~((1 as u8) << n))
    std_(g, h, S_FLAGS, T0)
}
