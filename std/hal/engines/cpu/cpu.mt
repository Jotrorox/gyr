// hal.engines.cpu: the engine every part has (docs/program.md §17). A
// program body, as std.program parsed it, becomes a routine of the core's
// own machine code at compile time: straight-line, cycle-counted code
// whose pin writes and reads fall on the body's cycles at the core's
// clock, with the waits as padding (gen.mt, the instruction set's half in
// isa.avr.mt and isa.arm.mt). The routine is kept in the program's Image,
// the flash constant P.image; the runtime (hal.avr.mt, hal.arm.mt) calls it
// through the intrinsic run_code with the program's state, a software FIFO
// each way and the registers the routine keeps between calls. A body runs
// as a burst with interrupts masked, from push, pop, start and the
// handle's irq, until a stream's FIFO stalls it (§17.4).
//
// The cycle contract: every pin event at its cycle (the body's, times the
// core's clock over the program's), within half a core cycle of rounding,
// measured from the start of its loop pass; refused, naming the wait that
// cannot be met, when the code between two events takes longer than the
// body gives it (§17.3). contract() is what the compiler checks against
// the instruction set's own cycle table (src/stack.c) and mote timing
// prints.

use std.program.{Header, Body, Token, S, Dir, Shift, Span, Msg, Text, msg, put, put_num, put_name, fail}

pub const NONE: u8 = 0xFF
pub const MACHINES: u32 = STATES     // programs the engine runs at once (the family's state slots)

// Why the routine returned (State.status).
pub const ST_FRESH: u8 = 0   // never run
pub const ST_IN: u8 = 1      // stalled: its in stream's FIFO is empty
pub const ST_OUT: u8 = 2     // stalled: its out stream's FIFO is full
pub const ST_IRQ: u8 = 3     // stalled at `irq wait N` until the CPU clears the flag
pub const ST_PIN: u8 = 4     // at a wait on a pin that does not hold yet: polled again
pub const ST_DONE: u8 = 5    // the body ran to its end

// The FIFOs between the CPU and the routine: four words each way.
pub const DEPTH: u8 = 4

// What lower makes of a program and the runtime runs (docs/program.md
// §17.2): the routine, position independent, and what load needs. Pins
// are not in it: load(GROUP = pin) gives them, so the same Image serves
// any pins.
pub struct Image {
    pub code: [u16; MAX_CODE],  // the routine: AVR words, Thumb halfwords
    pub len: u16,               // halfwords used
    pub drive: u8,              // bit g: group g is driven by the program
    pub counts: [u8; 8],        // the pins of each group
    pub ins: u8,                // the in stream's index, NONE
    pub outs: u8,               // the out stream's index, NONE
    pub adj: [u8; 4],           // stream k: push stores v << adj, pop gives the word >> adj
    pub cycles: u32,            // the body's cycles once through, for the dump
    pub hz: u32,                // the core clock the routine is timed for
    pub clock: u32,             // the program's clock (0: none, a cycle is a core cycle)
    pub regs: u8,               // bytes of registers the routine keeps in its state
    pub start: u16,             // the halfword where the body starts: the first resume point
    pub stack: u8,              // bytes the routine pushes while it runs
}

#[comptime]
pub fn image() -> Image {
    Image {
        code: [0; MAX_CODE],
        len: 0,
        drive: 0,
        counts: [0; 8],
        ins: NONE,
        outs: NONE,
        adj: [0; 4],
        cycles: 0,
        hz: 0,
        clock: 0,
        regs: 0,
        start: 0,
        stack: 0,
    }
}

// The core clock the routine is timed for: DEVICE.clock, what the part
// runs at (mote.toml's [target] clock, else the manifest's).
#[comptime]
pub fn core_hz() -> u32 {
    (DEVICE.clock / 1.hz()) as u32
}

// "program 'p'" and what follows: how errors name the program.
#[comptime]
pub fn engine_msg(h: &Header, what: &[u8]) -> Msg {
    var m = msg("program ")
    put_name(&mut m, &h.name)
    put(&mut m, what)
    m
}

// The engine's entry (docs/program.md §10): the body to an Image.
#[comptime]
pub fn lower(h: &Header, b: &Body, toks: &[Token]) -> Image {
    var g = gen(h, b)
    let img = g.img
    img
}

// The cycle contract the compiler checks (docs/program.md §17.3): the
// routine, and each pin event and loop pass with the halfwords run from
// its anchor and the core cycles they must take, which src/stack.c counts
// again with the instruction set's own cycle table.
pub struct Contract {
    pub isa: u8,            // 0 AVR, 1 Thumb on the Cortex-M0+, 2 on the Cortex-M33
    pub hz: u32,
    pub sio: u8,            // Thumb: the SIO's cost of a load or store, its BLOCKS entry's
    pub code: [u16; MAX_CODE],
    pub len: u16,
    pub ev: [Ev; ..MAX_EV],
    pub mode: u8,           // 1 a burst, 2 isr mode (docs/program.md §17.11)
    pub gap: u32,           // the shortest gap between two pin events, core cycles (0xFFFF_FFFF: none)
    pub min: u32,           // isr mode's minimum gap
    pub ymin: u32,          // the round trip a yield needs (isr mode's minimum pad)
    pub allow: u32,         // the allowance for other interrupts in min
    pub forced: bool,       // mote.toml chose the mode
}

#[comptime]
pub fn contract(h: &Header, b: &Body, toks: &[Token]) -> Contract {
    let g = gen(h, b)
    Contract { isa: isa_kind(h.sp), hz: g.img.hz, sio: io_cost(), code: g.img.code, len: g.img.len, ev: g.ev,
        mode: if g.isr { 2 } else { 1 }, gap: g.sel.gap, min: isa_isr_min(), ymin: isa_yield_min(),
        allow: isa_isr_allow(), forced: g.sel.forced }
}

// A call of a handle's method, as the compiler hands it to check_call
// (docs/program.md §10.1): the method's name and where it is called.
pub struct Call {
    pub method: [u8; ..16],
    pub sp: Span,
}

// What the cpu engine refuses at a handle's call (docs/program.md
// §17.11.7): set_clock on a program that runs as a burst, whose pin events
// are cycle-counted code timed for the core's clock when the body was
// lowered, which nothing rescales at run time; and on one in isr mode
// whose Image has no room for the table set_clock rescales.
#[comptime]
pub fn check_call(h: &Header, img: &Image, call: &Call) {
    if call.method != "set_clock" {
        return
    }
    let mark = img.code[MAX_CODE - 1]
    if (mark & 0x8000) == 0 {
        var m = engine_msg(h, " runs as a burst on the cpu engine: its timing is cycle-counted code fixed when the body is lowered, which set_clock cannot rescale (isr mode rescales its step table, docs/program.md §17.11.7)")
        fail(call.sp, &m)
    }
    if (mark & 0x4000) == 0 {
        var m = engine_msg(h, "'s routine and step table fill its Image on the cpu engine, which leaves no room for the table set_clock rescales (MAX_CODE)")
        fail(call.sp, &m)
    }
}
