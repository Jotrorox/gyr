// The cpu engine on Cortex-M (docs/program.md §17.6): the routine in
// ARMv6-M Thumb, each instruction with the Cortex-M0+'s cycles (docs/
// sim_cm.md §3) as from zero-wait memory: the runtime copies the routine
// into SRAM before it runs it, so no fetch waits on the XIP cache. A load
// or store takes its region's cost: 1 for the SIO (single-cycle I/O), 2
// for SRAM (the state).
//
// Registers: r0 the state, r1 the SIO's base, r2 and r3 temporaries, r12
// the routine's address at the entry; r4..r7 and r8..r11 what the walker
// allocates (a value whose register is high is moved through r2 or r3 to
// be used), saved on the stack at the entry and kept in the state between
// calls. A pin is driven by writing its bit to GPIO_OUT_XOR: no other pin
// is touched, and a group's pins are bits of one word (GPIO0..29).

use hal.device.{Arch}
use std.program.{Header, Body, Block, E, Un, Bin, IrqOp, Dir, Span, Msg, msg, put, put_num, put_name, fail}

pub const MAX_CODE: usize = 256   // halfwords of a routine
pub const STATES: u32 = 2
pub const ISA: u8 = 1

// The core the routine is checked for (docs/program.md §17.6), from the
// manifest's DEVICE.arch: 1 the Cortex-M0+ (ARMv6-M), 2 the Cortex-M33
// (ARMv8-M Main). The routine is ARMv6-M Thumb on both and its 16-bit
// instructions take the same cycles on both cores (docs/sim_cm.md §3.2),
// so the costs below hold for either; the contract check decodes and
// times the routine as this core's (src/contract.c), and a core whose
// cycles differ is refused here until it has its own costs.
#[comptime]
pub fn isa_kind(sp: Span) -> u8 {
    if DEVICE.arch == Arch.ArmV8mMain {
        return 2
    }
    if DEVICE.arch != Arch.ArmV6m {
        fail(sp, &msg("the cpu engine knows the cycles of the Cortex-M0+ and the Cortex-M33 only"))
    }
    1
}

// The state's layout (hal.arm.mt's State).
pub const S_STATUS: u8 = 0
pub const S_RUN: u8 = 1
pub const S_FLAGS: u8 = 2
pub const S_PRIM: u8 = 3
pub const S_HEAD: u8 = 4
pub const S_TAIL: u8 = 5
pub const S_OHEAD: u8 = 6
pub const S_OTAIL: u8 = 7
pub const S_PTR: u8 = 8
pub const S_SEEN: u8 = 16
pub const S_RES: u8 = 18
pub const S_RING: u8 = 20
pub const S_ORING: u8 = 36
pub const S_MASK: u8 = 52
pub const S_REGS: u8 = 84
pub const REGS_MAX: u8 = 8
// isr mode (isr.mt): NEXT in the state's spare byte, ADV, REGF and the
// timer's count at a region's start (RAW) in the last three words of the
// kept registers' space, which then holds five
pub const S_NEXT: u8 = 17
pub const S_RAW: u8 = 104
pub const S_ADV: u8 = 112
pub const S_REGF: u8 = 108

const T0: u8 = 2
const T1: u8 = 3
// The SIO's GPIO registers, offsets from its base: GPIO_IN and GPIO_OUT
// where they are on both parts; GPIO_OUT_CLR, GPIO_OUT_XOR and GPIO_OE_SET
// moved on the RP2350, whose SIO block has the parameter layout 2 (as the
// simulator's model, docs/sim_rp2.md §12).
const SIO_IN: u8 = 0x04
const SIO_OUT: u8 = 0x10

#[comptime]
fn sio_layout() -> u32 {
    for b in BLOCKS {
        if b.model == "sio" {
            for p in b.params {
                if p.key == "layout" {
                    return p.value
                }
            }
        }
    }
    1
}

#[comptime]
fn sio_out_clr() -> u8 { if sio_layout() == 2 { 0x20 } else { 0x18 } }

#[comptime]
fn sio_out_xor() -> u8 { if sio_layout() == 2 { 0x28 } else { 0x1C } }

#[comptime]
fn sio_oe_set() -> u8 { if sio_layout() == 2 { 0x38 } else { 0x24 } }

const FX_B: u8 = 0          // b label (11 bits)
const FX_BC: u8 = 1         // b<c> label (8 bits)
const FX_HI: u8 = 2         // movs r, #(label >> 8)
const FX_LO: u8 = 3         // adds r, #(label & 255)

// Conditions.
const EQ: u8 = 0
const NE: u8 = 1

// ---- encodings ---------------------------------------------------------------

#[comptime]
fn movs_i(g: &mut Gen, h: &Header, d: u8, k: u8) { emit(g, h, 0x2000 | (d as u16) << 8 | k as u16, 1) }

#[comptime]
fn adds_i(g: &mut Gen, h: &Header, d: u8, k: u8) { emit(g, h, 0x3000 | (d as u16) << 8 | k as u16, 1) }

#[comptime]
fn subs_i(g: &mut Gen, h: &Header, d: u8, k: u8) { emit(g, h, 0x3800 | (d as u16) << 8 | k as u16, 1) }

#[comptime]
fn cmp_i(g: &mut Gen, h: &Header, n: u8, k: u8) { emit(g, h, 0x2800 | (n as u16) << 8 | k as u16, 1) }

// mov between any registers (the high form; flags untouched).
#[comptime]
fn mov(g: &mut Gen, h: &Header, d: u8, m: u8) {
    if d != m {
        emit(g, h, 0x4600 | ((d as u16 & 8) << 4) | (m as u16) << 3 | (d as u16 & 7), 1)
    }
}

// The data-processing group: op Rdn, Rm (low registers).
#[comptime]
fn dp(g: &mut Gen, h: &Header, op: u16, d: u8, m: u8) { emit(g, h, 0x4000 | op << 6 | (m as u16) << 3 | d as u16, 1) }

const AND: u16 = 0
const EOR: u16 = 1
const ADC: u16 = 5
const SBC: u16 = 6
const TST: u16 = 8
const NEG: u16 = 9
const CMP: u16 = 10
const ORR: u16 = 12
const MUL: u16 = 13
const BIC: u16 = 14
const MVN: u16 = 15
const LSL: u16 = 2          // lsls Rdn, Rm: by a register
const LSR: u16 = 3

#[comptime]
fn adds_r(g: &mut Gen, h: &Header, d: u8, n: u8, m: u8) { emit(g, h, 0x1800 | (m as u16) << 6 | (n as u16) << 3 | d as u16, 1) }

#[comptime]
fn subs_r(g: &mut Gen, h: &Header, d: u8, n: u8, m: u8) { emit(g, h, 0x1A00 | (m as u16) << 6 | (n as u16) << 3 | d as u16, 1) }

#[comptime]
fn lsls(g: &mut Gen, h: &Header, d: u8, m: u8, k: u8) { emit(g, h, (k as u16 & 31) << 6 | (m as u16) << 3 | d as u16, 1) }

// lsrs and asrs by 1..32 (32 encodes as 0).
#[comptime]
fn lsrs(g: &mut Gen, h: &Header, d: u8, m: u8, k: u8) { emit(g, h, 0x0800 | (k as u16 & 31) << 6 | (m as u16) << 3 | d as u16, 1) }

#[comptime]
fn asrs(g: &mut Gen, h: &Header, d: u8, m: u8, k: u8) { emit(g, h, 0x1000 | (k as u16 & 31) << 6 | (m as u16) << 3 | d as u16, 1) }

// Loads and stores: through r0 (the state, SRAM: 2 cycles) or r1 (the
// SIO: 1).
#[comptime]
fn cost(n: u8) -> u32 { if n == 1 { io_cost() as u32 } else { 2 } }

#[comptime]
fn ldr(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x6800 | ((off as u16 / 4) << 6) | (n as u16) << 3 | t as u16, cost(n)) }

#[comptime]
fn str(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x6000 | ((off as u16 / 4) << 6) | (n as u16) << 3 | t as u16, cost(n)) }

#[comptime]
fn ldrb(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x7800 | (off as u16 << 6) | (n as u16) << 3 | t as u16, cost(n)) }

#[comptime]
fn strb(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x7000 | (off as u16 << 6) | (n as u16) << 3 | t as u16, cost(n)) }

#[comptime]
fn ldrh(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x8800 | ((off as u16 / 2) << 6) | (n as u16) << 3 | t as u16, cost(n)) }

#[comptime]
fn strh(g: &mut Gen, h: &Header, t: u8, n: u8, off: u8) { emit(g, h, 0x8000 | ((off as u16 / 2) << 6) | (n as u16) << 3 | t as u16, cost(n)) }

// A register's value in a low register: its own, or moved into tmp.
#[comptime]
fn lo(g: &mut Gen, h: &Header, r: u8, tmp: u8) -> u8 {
    if r < 8 {
        return r
    }
    mov(g, h, tmp, r)
    tmp
}

// After computing into lo(r, tmp): back into r when it is high.
#[comptime]
fn wb(g: &mut Gen, h: &Header, r: u8, tmp: u8) {
    if r >= 8 {
        mov(g, h, r, tmp)
    }
}

// The register to compute r's new value in.
#[comptime]
fn work(r: u8, tmp: u8) -> u8 { if r < 8 { r } else { tmp } }

// ---- jumps -------------------------------------------------------------------

pub fn isa_jump_cycles() -> u32 { 2 }

#[comptime]
pub fn isa_jump(g: &mut Gen, h: &Header, lab: u16) {
    fixup(g, h, lab, FX_B)
    emit(g, h, 0xE000, 2)
}

// b<c>: 1 cycle, 2 taken (the walker counts 1).
#[comptime]
fn bc(g: &mut Gen, h: &Header, c: u8, lab: u16) {
    fixup(g, h, lab, FX_BC)
    emit(g, h, 0xD000 | (c as u16) << 8, 1)
}

#[comptime]
pub fn isa_resolve(g: &mut Gen, h: &Header) {
    for i in 0..g.fix.len() {
        let f = g.fix[i]
        let to = g.labs[f.lab as usize] as i32
        let at = f.at as usize
        let k = to - f.at as i32 - 2
        if f.kind == FX_B {
            if k < -1024 || k > 1023 {
                fail(h.sp, &engine_msg(h, "'s routine is too long for a branch on Thumb: the cpu engine cannot lower it"))
            }
            g.img.code[at] = g.img.code[at] | (k as u16 & 0x7FF)
        } else if f.kind == FX_BC {
            if k < -128 || k > 127 {
                fail(h.sp, &engine_msg(h, "'s routine is too long for a conditional branch on Thumb (256 bytes): the cpu engine cannot lower it"))
            }
            g.img.code[at] = g.img.code[at] | (k as u16 & 0xFF)
        } else if f.kind == FX_HI {
            g.img.code[at] = g.img.code[at] | (to as u16 >> 8)
        } else {
            g.img.code[at] = g.img.code[at] | (to as u16 & 0xFF)
        }
    }
}

// ---- padding -----------------------------------------------------------------

#[comptime]
pub fn isa_pad(g: &mut Gen, h: &Header, n: u32) {
    var left = n
    while left >= 8 {
        var k = (left - 1) / 3
        if k > 255 {
            k = 255
        }
        // movs r3, #k ; subs r3, #1 ; bne .-2: 1 + 3k - 1
        movs_i(g, h, T1, k as u8)
        subs_i(g, h, T1, 1)
        emit(g, h, 0xD1FD, 0)
        g.c += 3 * k - 1 - 1
        left -= 3 * k
    }
    while left >= 2 {
        emit(g, h, 0xE7FF, 2)     // b .+2: the next instruction
        left -= 2
    }
    if left == 1 {
        emit(g, h, 0xBF00, 1)     // nop
    }
}

// ---- registers and the state ----------------------------------------------------

#[comptime]
pub fn isa_init(g: &mut Gen, h: &Header) {
    var r: u8 = 11
    while r >= 8 {
        g.free_hi.push(r)
        r -= 1
    }
    r = 7
    while r >= 4 {
        g.free_lo.push(r)
        r -= 1
    }
    g.labx = [label(g, h), label(g, h), label(g, h), NOLAB]
    for k in 0..h.pins.len() {
        g.mask[k] = take_reg(g, h, h.sp, true, false)
    }
}

#[comptime]
pub fn isa_word_reg(g: &mut Gen, h: &Header, nb: u8, sp: Span) -> u8 {
    take_reg(g, h, sp, false, true)
}

#[comptime]
pub fn isa_var_reg(g: &mut Gen, h: &Header, v: u8, sp: Span) -> Val {
    vreg(take_reg(g, h, sp, false, true), 1)
}

#[comptime]
pub fn isa_counter(g: &mut Gen, h: &Header, sp: Span) -> u8 {
    take_reg(g, h, sp, false, true)
}

#[comptime]
pub fn isa_resume(g: &mut Gen, h: &Header, first: bool) {
    if first {
        isa_jump(g, h, g.labx[1])
        let body = label(g, h)
        place(g, body)
        g.labx[3] = body
    }
}

// A label's halfword offset into r2: movs r2, #hi ; lsls r2, #8 ; adds r2, #lo.
#[comptime]
fn label_value(g: &mut Gen, h: &Header, lab: u16) {
    fixup(g, h, lab, FX_HI)
    movs_i(g, h, T0, 0)
    lsls(g, h, T0, T0, 8)
    fixup(g, h, lab, FX_LO)
    adds_i(g, h, T0, 0)
}

#[comptime]
pub fn isa_stall(g: &mut Gen, h: &Header, status: u8, lab: u16) {
    label_value(g, h, lab)
    strh(g, h, T0, 0, S_RES)
    movs_i(g, h, T1, status)
    isa_jump(g, h, g.labx[0])
}

// The entry: r4..r11 and lr pushed, PRIMASK kept and set, the SIO's base,
// the masks and the kept registers loaded, the jump to the resume point.
#[comptime]
pub fn isa_entry(g: &mut Gen, h: &Header) {
    emit(g, h, 0xB5F0, 6)     // push {r4-r7, lr}
    mov(g, h, 4, 8)
    mov(g, h, 5, 9)
    mov(g, h, 6, 10)
    mov(g, h, 7, 11)
    emit(g, h, 0xB4F0, 5)     // push {r4-r7}
    emit(g, h, 0xF3EF, 0)     // mrs r2, PRIMASK
    emit(g, h, 0x8210, 3)
    strb(g, h, T0, 0, S_PRIM)
    emit(g, h, 0xB672, 1)     // cpsid i
    mov(g, h, 12, 1)
    movs_i(g, h, 1, 0xD0)
    lsls(g, h, 1, 1, 24)
    for k in 0..h.pins.len() {
        let m = g.mask[k]
        ldr(g, h, work(m, T0), 0, S_MASK + 4 * k as u8)
        wb(g, h, m, T0)
    }
    for k in 0..g.togs.len() {
        tog_compute(g, h, k)
    }
    if g.persist.len() as u8 > REGS_MAX - (if g.isr { 3 } else { 0 }) {
        fail(h.sp, &engine_msg(h, if g.isr { " keeps more registers than the cpu engine's state holds on Cortex-M in isr mode (5)" } else { " keeps more registers than the cpu engine's state holds on Cortex-M (8)" }))
    }
    for k in 0..g.persist.len() {
        let r = g.persist[k]
        ldr(g, h, work(r, T0), 0, S_REGS + 4 * k as u8)
        wb(g, h, r, T0)
    }
    g.img.regs = g.persist.len() as u8
    g.img.stack = 36
    ldrh(g, h, T0, 0, S_RES)
    lsls(g, h, T0, T0, 1)
    emit(g, h, 0x4400 | (12 << 3) | T0 as u16, 1)    // add r2, r12
    emit(g, h, 0x4700 | (T0 as u16) << 3, 2)         // bx r2
}

#[comptime]
pub fn isa_exit(g: &mut Gen, h: &Header) {
    place(g, g.labx[0])
    for k in 0..g.persist.len() {
        let r = g.persist[k]
        str(g, h, lo(g, h, r, T0), 0, S_REGS + 4 * k as u8)
    }
    strb(g, h, T1, 0, S_STATUS)
    ldrb(g, h, T0, 0, S_PRIM)
    emit(g, h, 0xF382, 0)     // msr PRIMASK, r2
    emit(g, h, 0x8810, 3)
    lsls(g, h, 0, T1, 0)      // movs r0, r3
    emit(g, h, 0xBCF0, 5)     // pop {r4-r7}
    mov(g, h, 8, 4)
    mov(g, h, 9, 5)
    mov(g, h, 10, 6)
    mov(g, h, 11, 7)
    emit(g, h, 0xBDF0, 8)     // pop {r4-r7, pc}
    // the start: counters, out words, the driven pins low and outputs,
    // then a stop before the body
    place(g, g.labx[1])
    for k in 0..g.inits.len() {
        let v = g.inits[k]
        let r = (v & 0xFF) as u8
        movs_i(g, h, work(r, T0), (v >> 8) as u8)
        wb(g, h, r, T0)
    }
    for k in 0..4 {
        if g.st[k].reg != NONE && h.streams[k].dir == Dir.Out {
            let r = g.st[k].reg
            movs_i(g, h, work(r, T0), 0)
            wb(g, h, r, T0)
        }
    }
    for k in 0..h.pins.len() {
        if (g.img.drive & (1 << k)) != 0 {
            let m = lo(g, h, g.mask[k], T0)
            str(g, h, m, 1, sio_out_clr())
            str(g, h, m, 1, sio_oe_set())
        }
    }
    isa_stall(g, h, ST_FRESH, g.labx[3])
}

// ---- streams -----------------------------------------------------------------

#[comptime]
fn bit_of(g: &Gen, s: u8, off: u8) -> u8 {
    if g.st[s as usize].left { 31 - off } else { off }
}

#[comptime]
pub fn isa_shift(g: &mut Gen, h: &Header, s: u8, n: u8, sp: Span) {
    pins_off_stream(g, h, s, sp)
    let r = g.st[s as usize].reg
    let w = lo(g, h, r, T0)
    if g.st[s as usize].left {
        lsls(g, h, w, w, n)
    } else {
        lsrs(g, h, w, w, n)
    }
    wb(g, h, r, T0)
}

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
    ldrb(g, h, T0, 0, S_TAIL)
    ldrb(g, h, T1, 0, S_HEAD)
    dp(g, h, CMP, T0, T1)
    if ool == NOLAB {
        bc(g, h, NE, have)
        isa_stall(g, h, ST_IN, lab)
    } else {
        bc(g, h, EQ, ool)
    }
    place(g, have)
    lsls(g, h, T1, T0, 2)
    adds_r(g, h, T1, T1, 0)
    let r = g.st[s as usize].reg
    ldr(g, h, work(r, T1), T1, S_RING)
    wb(g, h, r, T1)
    adds_i(g, h, T0, 1)
    movs_i(g, h, T1, DEPTH - 1)
    dp(g, h, AND, T0, T1)
    strb(g, h, T0, 0, S_TAIL)
}

#[comptime]
pub fn isa_push_word(g: &mut Gen, h: &Header, s: u8, lab: u16) {
    isa_push_word_ool(g, h, s, lab, NOLAB)
}

#[comptime]
pub fn isa_push_word_ool(g: &mut Gen, h: &Header, s: u8, lab: u16, ool: u16) {
    let room = label(g, h)
    ldrb(g, h, T0, 0, S_OHEAD)
    adds_i(g, h, T0, 1)
    movs_i(g, h, T1, DEPTH - 1)
    dp(g, h, AND, T0, T1)
    ldrb(g, h, T1, 0, S_OTAIL)
    dp(g, h, CMP, T0, T1)
    if ool == NOLAB {
        bc(g, h, NE, room)
        isa_stall(g, h, ST_OUT, lab)
    } else {
        bc(g, h, EQ, ool)
    }
    place(g, room)
    ldrb(g, h, T0, 0, S_OHEAD)
    lsls(g, h, T1, T0, 2)
    adds_r(g, h, T1, T1, 0)
    let r = g.st[s as usize].reg
    str(g, h, lo(g, h, r, T0), T1, S_ORING)
    ldrb(g, h, T0, 0, S_OHEAD)
    adds_i(g, h, T0, 1)
    movs_i(g, h, T1, DEPTH - 1)
    dp(g, h, AND, T0, T1)
    strb(g, h, T0, 0, S_OHEAD)
    movs_i(g, h, work(r, T0), 0)
    wb(g, h, r, T0)
}

#[comptime]
pub fn isa_count_down(g: &mut Gen, h: &Header, cnt: u8, lab: u16) {
    let r = lo(g, h, cnt, T0)
    subs_i(g, h, r, 1)
    wb(g, h, cnt, T0)
    bc(g, h, EQ, lab)
}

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
    let c = g.st[t.s as usize].cnt
    movs_i(g, h, work(c, T0), t.passes)
    wb(g, h, c, T0)
}

#[comptime]
pub fn isa_make_room(g: &mut Gen, h: &Header, s: u8, n: u8, sp: Span) {
    let r = g.st[s as usize].reg
    let w = lo(g, h, r, T0)
    if g.st[s as usize].left {
        lsls(g, h, w, w, n)
    } else {
        lsrs(g, h, w, w, n)
    }
    wb(g, h, r, T0)
    g.room[s as usize] = n
}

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
    let q = if t.left { k - n - rel } else { t.count - k + rel }
    // v's low n bits at q: (v << (32 - n)) >> (32 - n - q), or'ed in
    if v.kind == VK_CONST {
        let bits = v.c & (((1 as u64) << n) - 1) as u32
        if bits == 0 {
            return
        }
        load_const(g, h, T1, bits << q)
    } else {
        let x = value_low(g, h, v, T1)
        lsls(g, h, T1, x, 32 - n)
        if 32 - n - q > 0 {
            lsrs(g, h, T1, T1, 32 - n - q)
        }
    }
    let w = lo(g, h, t.reg, T0)
    dp(g, h, ORR, w, T1)
    wb(g, h, t.reg, T0)
}

// A value in a low register (a stream's bits shifted down to bit 0, a
// constant moved in): r, or tmp.
#[comptime]
fn value_low(g: &mut Gen, h: &Header, v: Val, tmp: u8) -> u8 {
    if v.kind == VK_REG {
        return lo(g, h, v.reg, tmp)
    }
    if v.kind == VK_CONST {
        load_const(g, h, tmp, v.c)
        return tmp
    }
    let t = g.st[v.s as usize]
    let w = lo(g, h, t.reg, tmp)
    // bits off .. off + n of the register to the bottom
    if t.left {
        lsls(g, h, tmp, w, v.off)
        lsrs(g, h, tmp, tmp, 32 - v.n)
    } else {
        lsls(g, h, tmp, w, 32 - v.off - v.n)
        lsrs(g, h, tmp, tmp, 32 - v.n)
    }
    tmp
}

#[comptime]
fn load_const(g: &mut Gen, h: &Header, d: u8, c: u32) {
    if c < 256 {
        movs_i(g, h, d, c as u8)
        return
    }
    var started = false
    var k: i32 = 3
    while k >= 0 {
        let byte = ((c >> (8 * k as u32)) & 0xFF) as u8
        if started {
            lsls(g, h, d, d, 8)
            if byte != 0 {
                adds_i(g, h, d, byte)
            }
        } else if byte != 0 {
            movs_i(g, h, d, byte)
            started = true
        }
        k -= 1
    }
}

// ---- values ------------------------------------------------------------------

#[comptime]
pub fn isa_move(g: &mut Gen, h: &Header, d: Val, x: Val, sp: Span) {
    pins_off_reg(g, h, d, sp)
    let r = work(d.reg, T0)
    if x.kind == VK_REG {
        if x.reg < 8 {
            mov(g, h, d.reg, x.reg)
            return
        }
        mov(g, h, r, x.reg)
    } else if x.kind == VK_CONST {
        load_const(g, h, r, x.c)
    } else {
        let v = value_low(g, h, x, r)
        mov(g, h, r, v)
    }
    wb(g, h, d.reg, T0)
}

#[comptime]
fn ex(g: &mut Gen, h: &Header, sp: Span) -> u8 {
    if g.exr == NONE {
        g.exr = take_reg(g, h, sp, false, false)
    }
    g.exr
}

#[comptime]
fn to_ex(g: &mut Gen, h: &Header, x: Val, sp: Span) -> Val {
    let e = ex(g, h, sp)
    let d = vreg(e, 1)
    if x.kind == VK_REG && x.reg == e {
        return d
    }
    isa_move(g, h, d, x, sp)
    d
}

#[comptime]
pub fn isa_unary(g: &mut Gen, h: &Header, op: Un, x: Val, sp: Span) -> Val {
    if x.kind == VK_CONST {
        return vconst(match op { Un.Not => if x.c == 0 { 1 } else { 0 }, Un.Inv => ~x.c, Un.Neg => 0 - x.c })
    }
    let d = to_ex(g, h, x, sp)
    let r = lo(g, h, d.reg, T0)
    match op {
        Un.Inv => dp(g, h, MVN, r, r),
        Un.Neg => dp(g, h, NEG, r, r),
        Un.Not => {
            // (r == 0): negs sets C when r is 0
            dp(g, h, NEG, T1, r)
            movs_i(g, h, r, 0)
            dp(g, h, ADC, r, r)
        }
    }
    wb(g, h, d.reg, T0)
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
    if y.kind == VK_REG && y.reg == g.exr {
        fail(sp, &engine_msg(h, ": the cpu engine computes an expression from the left, one operation at a time; give the right side of this one its own variable"))
    }
    if (op == Bin.Shl || op == Bin.Shr) && y.kind != VK_CONST {
        fail(sp, &engine_msg(h, ": the cpu engine shifts by a constant"))
    }
    let d = to_ex(g, h, x, sp)
    let r = lo(g, h, d.reg, T0)
    if op == Bin.Shl || op == Bin.Shr {
        if y.c >= 32 {
            movs_i(g, h, r, 0)
        } else if y.c > 0 {
            if op == Bin.Shl { lsls(g, h, r, r, y.c as u8) } else { lsrs(g, h, r, r, y.c as u8) }
        }
        wb(g, h, d.reg, T0)
        return d
    }
    let z = value_low(g, h, y, T1)
    match op {
        Bin.Add => adds_r(g, h, r, r, z),
        Bin.Sub => subs_r(g, h, r, r, z),
        Bin.And => dp(g, h, AND, r, z),
        Bin.Or => dp(g, h, ORR, r, z),
        Bin.Xor => dp(g, h, EOR, r, z),
        _ => {
            // r = (r == z) or (r != z): subs, then negs's carry
            subs_r(g, h, r, r, z)
            dp(g, h, NEG, T1, r)       // C set when r was 0
            movs_i(g, h, r, 0)
            dp(g, h, ADC, r, r)
            if op == Bin.Ne {
                movs_i(g, h, T1, 1)
                dp(g, h, EOR, r, T1)
            }
        }
    }
    wb(g, h, d.reg, T0)
    d
}

// ---- pins --------------------------------------------------------------------

// The register that toggles group gr by x: the mask when x is all ones,
// else x << the group's first pin, computed at the entry.
#[comptime]
fn tog_reg(g: &mut Gen, h: &Header, gr: u8, x: u32, sp: Span) -> u8 {
    let ones = ((1 as u64) << h.pins[gr as usize].count) as u32 - 1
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
    let r = take_reg(g, h, sp, true, false)
    g.togs.push(key)
    g.togr.push(r)
    r
}

// togr[k] = x × (mask & -mask).
#[comptime]
fn tog_compute(g: &mut Gen, h: &Header, k: usize) {
    let gr = (g.togs[k] >> 16) as usize
    let x = g.togs[k] & 0xFFFF
    let m = lo(g, h, g.mask[gr], T1)
    dp(g, h, NEG, T0, m)
    dp(g, h, AND, T0, m)
    load_const(g, h, T1, x)
    dp(g, h, MUL, T0, T1)
    mov(g, h, g.togr[k], T0)
}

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
        if g.pk[k] == PK_V && g.pvl[k].kind == VK_REG && g.pvl[k].reg == d.reg {
            to_d(g, h, k as u8, sp)
        }
    }
}

// mask if bit 0 of a 1-bit source differs from want_one's sense, else 0,
// into d: (src bit at 31, spread) & mask, inverted first for a 1.
#[comptime]
fn spread(g: &mut Gen, h: &Header, d: u8, v: Val, gr: u8, invert: bool) {
    if v.kind == VK_BITS {
        let w = lo(g, h, g.st[v.s as usize].reg, d)
        lsls(g, h, d, w, 31 - bit_of(g, v.s, v.off))
    } else {
        let w = lo(g, h, v.reg, d)
        lsls(g, h, d, w, 31)
    }
    asrs(g, h, d, d, 31)
    if invert {
        dp(g, h, MVN, d, d)
    }
    let m = lo(g, h, g.mask[gr as usize], T1)
    dp(g, h, AND, d, m)
}

#[comptime]
pub fn to_d(g: &mut Gen, h: &Header, gr: u8, sp: Span) {
    let k = gr as usize
    if g.pk[k] == PK_D {
        return
    }
    if g.cur[k] == NONE {
        g.cur[k] = take_reg(g, h, sp, true, true)
    }
    let cur = g.cur[k]
    if g.pk[k] == PK_K {
        if g.pv[k] == 0 {
            movs_i(g, h, T0, 0)
            mov(g, h, cur, T0)
        } else {
            mov(g, h, cur, tog_reg(g, h, gr, g.pv[k], sp))
        }
    } else if g.pk[k] == PK_V {
        spread(g, h, T0, g.pvl[k], gr, false)
        mov(g, h, cur, T0)
    } else {
        ldr(g, h, T0, 1, SIO_OUT)
        let m = lo(g, h, g.mask[k], T1)
        dp(g, h, AND, T0, m)
        mov(g, h, cur, T0)
    }
    g.pk[k] = PK_D
}

#[comptime]
pub fn isa_pin_write(g: &mut Gen, h: &Header, b: &Body, gr: u8, v: Val, sp: Span) {
    let k = gr as usize
    let ones = ((1 as u64) << h.pins[k].count) as u32 - 1
    if g.pk[k] == PK_U || (g.pk[k] == PK_V && v.kind != VK_CONST) {
        to_d(g, h, gr, sp)
    }
    var t: u8 = T0
    var newv = false
    if v.kind == VK_CONST {
        let nv = v.c & ones
        if g.pk[k] == PK_K {
            if g.pv[k] == nv {
                return
            }
            t = lo(g, h, tog_reg(g, h, gr, g.pv[k] ^ nv, sp), T0)
        } else if g.pk[k] == PK_V {
            spread(g, h, T0, g.pvl[k], gr, nv != 0)
        } else {
            mov(g, h, T0, g.cur[k])
            if nv != 0 {
                let x = lo(g, h, tog_reg(g, h, gr, nv, sp), T1)
                dp(g, h, EOR, T0, x)
            }
        }
    } else {
        if g.pk[k] == PK_K {
            spread(g, h, T0, v, gr, g.pv[k] != 0)
        } else {
            // D: the new value spread into r12's place via r3, the toggle cur ^ new
            spread(g, h, T0, v, gr, false)
            mov(g, h, 12, T0)
            mov(g, h, T1, g.cur[k])
            dp(g, h, EOR, T0, T1)
            newv = true
        }
    }
    pin_event(g, h, b, sp, "the pin write", false)
    str(g, h, t, 1, sio_out_xor())
    if v.kind == VK_CONST {
        g.pk[k] = PK_K
        g.pv[k] = v.c & ones
    } else if newv {
        mov(g, h, g.cur[k], 12)
    } else {
        g.pk[k] = PK_V
        g.pvl[k] = v
    }
}

// Group gr, of several pins, = v, a computed value: its low bits (the
// group's count of them) shifted up to the group's first pin, which the
// state holds (S_PTR), by a register; the toggle against cur to
// GPIO_OUT_XOR (the event).
#[comptime]
pub fn isa_pin_write_wide(g: &mut Gen, h: &Header, b: &Body, gr: u8, v: Val, sp: Span) {
    let k = gr as usize
    let count = h.pins[k].count
    to_d(g, h, gr, sp)
    let w = value_low(g, h, v, T0)
    if v.kind != VK_BITS || v.n > count {
        lsls(g, h, T0, w, 32 - count)
        lsrs(g, h, T0, T0, 32 - count)
    } else {
        mov(g, h, T0, w)
    }
    ldrb(g, h, T1, 0, S_PTR + gr)
    dp(g, h, LSL, T0, T1)
    mov(g, h, 12, T0)
    mov(g, h, T1, g.cur[k])
    dp(g, h, EOR, T0, T1)
    pin_event(g, h, b, sp, "the pin write", false)
    str(g, h, T0, 1, sio_out_xor())
    mov(g, h, g.cur[k], 12)
    g.pk[k] = PK_D
}

// A group of several pins read (the event: the load) as a number: GPIO_IN
// masked, shifted down by the group's first pin.
#[comptime]
fn pin_read_wide(g: &mut Gen, h: &Header, b: &Body, gr: u8, sp: Span) -> Val {
    let k = gr as usize
    let m = lo(g, h, g.mask[k], T1)
    pin_event(g, h, b, sp, "the pin read", true)
    ldr(g, h, T0, 1, SIO_IN)
    dp(g, h, AND, T0, m)
    ldrb(g, h, T1, 0, S_PTR + gr)
    dp(g, h, LSR, T0, T1)
    let e = ex(g, h, sp)
    mov(g, h, e, T0)
    vreg(e, 1)
}

#[comptime]
pub fn isa_pin_read(g: &mut Gen, h: &Header, b: &Body, gr: u8, sp: Span) -> Val {
    let k = gr as usize
    if h.pins[k].count != 1 {
        return pin_read_wide(g, h, b, gr, sp)
    }
    let m = lo(g, h, g.mask[k], T1)
    pin_event(g, h, b, sp, "the pin read", true)
    ldr(g, h, T0, 1, SIO_IN)
    dp(g, h, AND, T0, m)
    // 0 or 1: negs sets C when T0 is 0
    dp(g, h, NEG, T0, T0)
    movs_i(g, h, T0, 0)
    dp(g, h, ADC, T0, T0)
    movs_i(g, h, T1, 1)
    dp(g, h, EOR, T0, T1)
    let e = ex(g, h, sp)
    mov(g, h, e, T0)
    vreg(e, 1)
}

#[comptime]
pub fn isa_wait_pin(g: &mut Gen, h: &Header, gr: u8, level: bool, sp: Span) {
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    let m = lo(g, h, g.mask[gr as usize], T1)
    ldr(g, h, T0, 1, SIO_IN)
    dp(g, h, TST, T0, m)
    bc(g, h, if level { NE } else { EQ }, go)
    // not yet: spin, unless the CPU has words to take from the out FIFO
    if g.img.outs == NONE {
        isa_jump(g, h, chk)
    } else {
        ldrb(g, h, T0, 0, S_OHEAD)
        ldrb(g, h, T1, 0, S_OTAIL)
        dp(g, h, CMP, T0, T1)
        bc(g, h, EQ, chk)
        isa_stall(g, h, ST_PIN, chk)
    }
    place(g, go)
}

// ---- conditions and loops ------------------------------------------------------

pub struct Cond {
    pub c: u8,      // the condition that goes to the else part
}

#[comptime]
pub fn isa_cond(g: &mut Gen, h: &Header, b: &Body, c: u16, sp: Span) -> Cond {
    let n0 = g.nevt
    var neg = false
    var e = c
    if let E.Unary(Un.Not, a) = b.exprs[e as usize].e {
        neg = true
        e = a
    }
    if let E.Binary(op, l, r) = b.exprs[e as usize].e {
        if op == Bin.Eq || op == Bin.Ne {
            let x = value(g, h, b, l, sp)
            let y = value(g, h, b, r, sp)
            let a = value_low(g, h, x, T0)
            if a == T1 {
                mov(g, h, T0, T1)
            }
            let ar = if a == T1 { T0 } else { a }
            let z = value_low(g, h, y, T1)
            if g.nevt == n0 && !g.lag_set {
                at_time(g, h, b, sp, "the if's test")
            }
            dp(g, h, CMP, ar, z)
            let eq = op == Bin.Eq
            return Cond { c: if eq == neg { EQ } else { NE } }
        }
    }
    let x = value(g, h, b, e, sp)
    let a = value_low(g, h, x, T0)
    if g.nevt == n0 && !g.lag_set {
        at_time(g, h, b, sp, "the if's test")
    }
    cmp_i(g, h, a, 0)
    Cond { c: if neg { NE } else { EQ } }
}

#[comptime]
pub fn isa_branch_false(g: &mut Gen, h: &Header, c: Cond, lab: u16) {
    bc(g, h, c.c, lab)
}

pub fn isa_branch_taken_extra() -> u32 { 1 }

#[comptime]
pub fn isa_set_counter(g: &mut Gen, h: &Header, cnt: u8, n: u32, sp: Span) {
    if n > 255 {
        fail(sp, &engine_msg(h, ": the cpu engine counts a loop to 255"))
    }
    movs_i(g, h, work(cnt, T0), n as u8)
    wb(g, h, cnt, T0)
}

// subs ; bne head: 3 cycles back, 2 out (with a high counter, 2 more for
// the moves).
pub fn isa_loop_cycles() -> u32 { 3 }
pub fn isa_loop_exit_saving() -> u32 { 1 }

#[comptime]
pub fn isa_loop(g: &mut Gen, h: &Header, cnt: u8, head: u16) {
    if cnt >= 8 {
        fail(h.sp, &engine_msg(h, " needs more low registers for its loop counters than the cpu engine has on Cortex-M"))
    }
    subs_i(g, h, cnt, 1)
    bc(g, h, NE, head)
    g.c += 1
}

#[comptime]
pub fn isa_irq(g: &mut Gen, h: &Header, op: IrqOp, n: u8, sp: Span) {
    ldrb(g, h, T0, 0, S_FLAGS)
    movs_i(g, h, T1, (1 as u8) << n)
    if op == IrqOp.Clear {
        dp(g, h, BIC, T0, T1)
    } else {
        dp(g, h, ORR, T0, T1)
    }
    strb(g, h, T0, 0, S_FLAGS)
    if op == IrqOp.Wait {
        let chk = label(g, h)
        let go = label(g, h)
        place(g, chk)
        ldrb(g, h, T0, 0, S_FLAGS)
        movs_i(g, h, T1, (1 as u8) << n)
        dp(g, h, TST, T0, T1)
        bc(g, h, EQ, go)
        isa_stall(g, h, ST_IRQ, chk)
        place(g, go)
    }
}

// A load or store's cycles through the SIO: its BLOCKS entry's cost
// (docs/sim_cm.md §6: 1 on the RP2040, a single-cycle I/O port).
#[comptime]
pub fn io_cost() -> u8 {
    for b in BLOCKS {
        if b.model == "sio" {
            return b.cost
        }
    }
    2
}

// ---- isr mode (isr.mt) -------------------------------------------------------------

// The round trip from a step's stall to the next step's resume point when
// the compare is due at once (docs/program.md §17.11.4), measured on the
// simulator and rounded up: a pad this long or longer is a yield.
pub fn isa_yield_min() -> u32 { 1200 }

// The minimum gap between two pin events: the round trip, the step's own
// code (up to 100 cycles) and an allowance of 300 cycles for the other
// interrupts that may delay a step.
pub fn isa_isr_min() -> u32 { isa_yield_min() + 100 + isa_isr_allow() }
pub fn isa_isr_allow() -> u32 { 300 }

pub fn isa_slot_cycles() -> u32 { 3 }

#[comptime]
pub fn isa_resume_cycles(h: &Header) -> u32 { 0 }

#[comptime]
pub fn isa_after_resume(g: &mut Gen, h: &Header) {}

// slot = v: movs r2, #v ; strb (NEXT) or str (the words) to the state.
#[comptime]
pub fn isa_set_slot(g: &mut Gen, h: &Header, slot: u8, v: u8) {
    movs_i(g, h, T0, v)
    if slot == SL_NEXT {
        strb(g, h, T0, 0, S_NEXT)
    } else {
        str(g, h, T0, 0, if slot == SL_ADV { S_ADV } else { S_REGF })
    }
}

// The timer's count into RAW: its address built in r2 a byte at a time,
// ldr r3, [r2] ; str r3, [r0, #RAW].
#[comptime]
pub fn isa_timer_read(g: &mut Gen, h: &Header) {
    let a = CPU_TIMER_COUNT
    movs_i(g, h, T0, (a >> 24) as u8)
    for k in 0..3 {
        lsls(g, h, T0, T0, 8)
        let byte = ((a >> (16 - 8 * k)) & 0xFF) as u8
        if byte != 0 {
            adds_i(g, h, T0, byte)
        }
    }
    ldr(g, h, T1, T0, 0)
    str(g, h, T1, 0, S_RAW)
}

pub fn isa_timer_read_after() -> u32 { 2 + 3 }

// A wait on a pin in isr mode: looked at from the timer every poll (entry
// k, from the step's own compare) until it holds.
#[comptime]
pub fn isa_wait_pin_isr(g: &mut Gen, h: &Header, gr: u8, level: bool, k: u8, sp: Span) {
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    let m = lo(g, h, g.mask[gr as usize], T1)
    ldr(g, h, T0, 1, SIO_IN)
    dp(g, h, TST, T0, m)
    bc(g, h, if level { NE } else { EQ }, go)
    isa_set_slot(g, h, SL_NEXT, k)
    isa_stall(g, h, ST_TIME, chk)
    place(g, go)
}

// wait irq n: in isr mode looked at from the timer every poll (entry k)
// until flag n is set (by another program in isr mode, or the CPU's
// irq_set), which it then clears; as a burst (k NONE) a stall (ST_IRQ)
// until the flags change.
#[comptime]
pub fn isa_wait_irq(g: &mut Gen, h: &Header, n: u8, k: u8, sp: Span) {
    let chk = label(g, h)
    let go = label(g, h)
    place(g, chk)
    ldrb(g, h, T0, 0, S_FLAGS)
    movs_i(g, h, T1, (1 as u8) << n)
    dp(g, h, TST, T0, T1)
    bc(g, h, NE, go)
    if k == NONE {
        isa_stall(g, h, ST_IRQ, chk)
    } else {
        isa_set_slot(g, h, SL_NEXT, k)
        isa_stall(g, h, ST_TIME, chk)
    }
    place(g, go)
    dp(g, h, BIC, T0, T1)
    strb(g, h, T0, 0, S_FLAGS)
}
