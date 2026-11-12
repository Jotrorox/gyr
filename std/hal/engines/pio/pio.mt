// hal.engines.pio: the PIO engine of the program construct (docs/program.md
// §10–§14). A program body, as std.program parsed it, becomes PIO
// instruction words at compile time (lower: seq.mt for the sequence
// grammar, asm.mt for `asm { pioasm }`), the state machine's
// configuration registers beside them, all in one Image the compiler keeps
// as a flash constant; assign (assign.mt) places every loaded program on a
// block, a state machine and instruction slots; dump (dump.mt) is what
// `mote check --programs` prints; hal.mt is the runtime the program's
// handle calls (load, start, the FIFOs). The engine is the manifest's: a
// part whose CAPS.programs is "pio" has it, and its blocks are the
// manifest's BLOCKS of model "pio".

use std.program.{Header, Body, Token, S, Dir, Shift, Span, Msg, msg, put, put_num, put_name, fail}

pub const SLOTS: u32 = 32      // instruction slots of a block, shared by its machines
pub const MACHINES: u32 = 4    // state machines of a block
pub const NONE: u8 = 0xFF      // no group, no origin
pub const MAX_GPIO: usize = 4  // words that wait on a GPIO outside the input group

// The instructions (RP2040 datasheet §3.4): bits 15:13.
pub const JMP: u16 = 0
pub const WAIT: u16 = 1
pub const IN: u16 = 2
pub const OUT: u16 = 3
pub const PUSHPULL: u16 = 4
pub const MOV: u16 = 5
pub const IRQ: u16 = 6
pub const SET: u16 = 7

// Operands, by the field they go in.
pub const PINS: u16 = 0
pub const X: u16 = 1
pub const Y: u16 = 2
pub const NULL: u16 = 3
pub const PINDIRS: u16 = 4
pub const ISR: u16 = 6
pub const OSR: u16 = 7
pub const NOP_WORD: u16 = 0xA042   // mov y, y

// What `lower` makes of a program and the runtime loads (docs/program.md
// §12). Words are program-relative: a jump's target and the wrap count
// from 0, and load adds the program's offset in the block. Pin bases are
// 0 in the configuration words: the pins are given to load(), which puts
// each group's first pin where the *_group fields say.
pub struct Image {
    pub words: [u16; 32],
    pub len: u8,
    pub wrap_target: u8,
    pub wrap: u8,
    pub origin: u8,          // NONE: anywhere; else the slot .origin asks for
    pub side_bits: u8,       // PINCTRL.SIDESET_COUNT, the enable bit included
    pub side_opt: bool,      // EXECCTRL.SIDE_EN
    pub side_pindirs: bool,  // EXECCTRL.SIDE_PINDIR
    pub clkdiv: u32,
    pub execctrl: u32,
    pub shiftctrl: u32,
    pub pinctrl: u32,
    pub out_group: u8,       // OUT_BASE (and MOV PINS); NONE when nothing is written so
    pub set_group: u8,       // SET_BASE
    pub side_group: u8,      // SIDESET_BASE
    pub in_group: u8,        // IN_BASE (IN PINS, WAIT PIN)
    pub jmp_group: u8,       // EXECCTRL.JMP_PIN
    pub drive: u8,           // bit g: group g is an output (pin function and direction)
    pub counts: [u8; 8],     // the pins of each group
    pub gpio: [u16; 4],      // WAIT GPIO words: index | group << 8, the group's pin added at load
    pub ngpio: u8,
    pub preset: u8,          // bit 0: X is set to x at load, bit 1: Y to y
    pub x: u32,
    pub y: u32,
    pub adj: [u8; 4],        // stream k: an in stream's word goes << adj into TXF, an out one's >> adj from RXF
    pub cycles: u32,         // the body's cycles once through (std.program's), for the dump
}

#[comptime]
pub fn image() -> Image {
    Image {
        words: [0; 32],
        len: 0,
        wrap_target: 0,
        wrap: 0,
        origin: NONE,
        side_bits: 0,
        side_opt: false,
        side_pindirs: false,
        clkdiv: 0x0001_0000,
        execctrl: 0,
        shiftctrl: 0,
        pinctrl: 0,
        out_group: NONE,
        set_group: NONE,
        side_group: NONE,
        in_group: NONE,
        jmp_group: NONE,
        drive: 0,
        counts: [0; 8],
        gpio: [0; 4],
        ngpio: 0,
        preset: 0,
        x: 0,
        y: 0,
        adj: [0; 4],
        cycles: 0,
    }
}

// One instruction: op, the 3-bit field of bits 7:5, the 5-bit field.
#[comptime]
pub fn ins(op: u16, a: u16, idx: u16) -> u16 {
    op << 13 | a << 5 | idx
}

// "'p' (the PIO engine)": how errors name the program and the engine.
#[comptime]
pub fn engine_msg(h: &Header, what: &[u8]) -> Msg {
    var m = msg("program ")
    put_name(&mut m, &h.name)
    put(&mut m, what)
    m
}

// ---- the configuration ---------------------------------------------------------

// The clock system: what the startup runs clk_sys at.
#[comptime]
pub fn clk_sys() -> u32 {
    (DEVICE.clock / 1.hz()) as u32
}

// CLKDIV for a machine clock of hz from clk_sys: INT.FRAC (16.8), the
// divisor rounded to the nearest 1/256. A clock the divider cannot make
// within 1/1000 (0.1 %) is refused naming the nearest one it can; one
// above clk_sys or below clk_sys / 65536 too.
#[comptime]
pub fn clkdiv(h: &Header) -> u32 {
    let sys = clk_sys() as u64
    if h.clock == 0 {
        return 0x0001_0000
    }
    let hz = h.clock as u64
    let d = (sys * 256 + hz / 2) / hz
    if d < 256 || d > 65536 * 256 {
        var m = engine_msg(h, "'s clock of ")
        put_num(&mut m, hz)
        put(&mut m, " Hz is outside what a PIO state machine's divider makes from clk_sys (")
        put_num(&mut m, sys)
        put(&mut m, " Hz): ")
        put_num(&mut m, (sys + 32768) / 65536)
        put(&mut m, " Hz to ")
        put_num(&mut m, sys)
        put(&mut m, " Hz")
        fail(h.sp, &m)
    }
    let got = sys * 256 / d
    let err = if got > hz { got - hz } else { hz - got }
    if err * 1000 > hz {
        var m = engine_msg(h, "'s clock of ")
        put_num(&mut m, hz)
        put(&mut m, " Hz is not a divisor the PIO makes from clk_sys (")
        put_num(&mut m, sys)
        put(&mut m, " Hz) within 0.1 %: the nearest is ")
        put_num(&mut m, got)
        put(&mut m, " Hz (divisor ")
        put_num(&mut m, d / 256)
        put(&mut m, " + ")
        put_num(&mut m, d % 256)
        put(&mut m, "/256)")
        fail(h.sp, &m)
    }
    let int = if d >= 65536 * 256 { 0 } else { d / 256 }
    ((int << 16) | ((d % 256) << 8)) as u32
}

// SHIFTCTRL and the streams' adjustments from the header (docs/program.md
// §12.3): the in stream (CPU to program) is the OSR with autopull at its
// bit count, the out stream the ISR with autopush; a FIFO the program
// does not use joins the other, 8 deep. PIO has one FIFO each way.
#[comptime]
pub fn streams(h: &Header, img: &mut Image) {
    var sc: u32 = 0x000C_0000   // both shift directions right, as at reset
    var ins_ = NONE
    var outs = NONE
    for k in 0..h.streams.len() {
        let st = &h.streams[k]
        let n = if st.count == 32 { 0 } else { st.count as u32 }
        if st.dir == Dir.In {
            if ins_ != NONE {
                var m = engine_msg(h, " has two in streams, ")
                put_name(&mut m, &h.streams[ins_ as usize].name)
                put(&mut m, " and ")
                put_name(&mut m, &st.name)
                put(&mut m, ": the PIO engine has one FIFO from the CPU to a state machine")
                fail(st.sp, &m)
            }
            ins_ = k as u8
            sc = sc | 1 << 17 | n << 25
            if st.shift == Shift.Left {
                sc = sc & ~(1 << 19)
                img.adj[k] = 32 - st.width
            }
        } else {
            if outs != NONE {
                var m = engine_msg(h, " has two out streams, ")
                put_name(&mut m, &h.streams[outs as usize].name)
                put(&mut m, " and ")
                put_name(&mut m, &st.name)
                put(&mut m, ": the PIO engine has one FIFO from a state machine to the CPU")
                fail(st.sp, &m)
            }
            outs = k as u8
            sc = sc | 1 << 16 | n << 20
            if st.shift == Shift.Left {
                sc = sc & ~(1 << 18)
            } else {
                img.adj[k] = 32 - st.count
            }
        }
    }
    if ins_ != NONE && outs == NONE {
        sc = sc | 1 << 30
    }
    if outs != NONE && ins_ == NONE {
        sc = sc | 1 << 31
    }
    img.shiftctrl = sc
}

// PINCTRL's counts and EXECCTRL's side-set and wrap, once the groups and
// the words are known.
#[comptime]
pub fn finish(h: &Header, img: &mut Image) {
    for g in 0..h.pins.len() {
        img.counts[g] = h.pins[g].count
        if h.pins[g].dir != Dir.In {
            img.drive = img.drive | (1 as u8) << g
        }
    }
    var pc: u32 = 0
    if img.out_group != NONE {
        pc = pc | (img.counts[img.out_group as usize] as u32) << 20
    }
    if img.set_group != NONE {
        pc = pc | (img.counts[img.set_group as usize] as u32) << 26
    }
    pc = pc | (img.side_bits as u32) << 29
    img.pinctrl = pc
    var ex: u32 = (img.wrap as u32) << 12 | (img.wrap_target as u32) << 7
    if img.side_opt {
        ex = ex | 1 << 30
    }
    if img.side_pindirs {
        ex = ex | 1 << 29
    }
    img.execctrl = ex
    img.clkdiv = clkdiv(h)
    streams(h, img)
}

// The engine's entry (docs/program.md §10): the body's statements, or
// its asm block, to an Image.
#[comptime]
pub fn lower(h: &Header, b: &Body, toks: &[Token]) -> Image {
    var img = image()
    if b.top.len == 1 {
        let s = b.kids[b.top.first as usize] as usize
        if let S.Asm(first, len) = b.stmts[s].s {
            assemble(h, toks, first as usize, len as usize, b.stmts[s].sp, &mut img)
            finish(h, &mut img)
            return img
        }
    }
    lower_seq(h, b, &mut img)
    img.cycles = b.cycles
    finish(h, &mut img)
    img
}
