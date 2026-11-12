// std.program: what the compiler hands the body parser (docs/program.md §5).
//
// For each `program NAME { ... }` the compiler parses the header lines
// (clock, in, out, inout, balanced), because the type checker needs the pin
// and stream types, and hands this module the rest as values: a Header and
// the body's tokens, a [Token]. parse() (parse.mt) turns them into the
// sequence AST, at compile time. Nothing here is ever compiled to code:
// every function is #[comptime].

// Where a token is: the file and byte range the compiler reports errors
// at, and its line and column for dumps. The first three fields are the
// ones error_at reads.
pub struct Span {
    pub file: u32,
    pub start: u32,
    pub end: u32,
    pub line: u32,
    pub col: u32,
}

pub enum Kind {
    Newline,   // the end of a line: a statement may end here
    Ident,     // a name: wait, irq, data, tx, ...
    Keyword,   // let, loop, if, else, asm, true, false, ... (text says which)
    Int,       // an integer literal; value
    Qty,       // 375.ns(), 4.cycles(): value in the unit's base, unit
    Literal,   // any other literal (a decimal, a string): never valid here
    Punct,     // an operator or bracket; text says which
    End,       // after the last token, at the closing brace
}

// The unit of a Qty token, its value in the base unit.
pub enum Unit { None, Duration, Frequency, Voltage, Cycles }

pub struct Token {
    pub kind: Kind,
    pub text: [u8; ..32],   // the source text (a Qty's whole `375.ns()`)
    pub value: u64,         // Int: the value; Qty: ns, Hz, mV or cycles
    pub unit: Unit,
    pub sp: Span,
}

pub enum Dir { In, Out, InOut }

pub enum Shift { Left, Right }

// `out data: 1 pin`: count pins, consecutive from the one load() is given.
pub struct Pins {
    pub name: [u8; ..32],
    pub dir: Dir,
    pub count: u8,
    pub sp: Span,
}

// `in tx: u32 shift left 24`: a FIFO between the CPU and the program; In
// carries words from the CPU, Out to it. width is the word's bits, count
// the bits of each word the program shifts out (In) or in (Out).
pub struct Stream {
    pub name: [u8; ..32],
    pub dir: Dir,
    pub width: u8,
    pub count: u8,
    pub shift: Shift,
    pub sp: Span,
}

pub struct Header {
    pub name: [u8; ..32],
    pub sp: Span,
    pub clock: u32,          // Hz; 0 when there is no clock line
    pub balanced: bool,      // the `balanced` line: if/else branches must take equal time
    pub pins: [Pins; ..8],
    pub streams: [Stream; ..4],
    pub mode: u8,            // [program.NAME] mode: 0 not given, 1 "burst", 2 "isr" (the cpu engine's, docs/program.md §17.11)
    pub mode_sp: Span,       // where mote.toml gives it (the program's name when it does not)
}

// ---- errors ----------------------------------------------------------------

// Reports msg as an error at sp, a span of the user's program, and ends
// the evaluation: the error points at the body's line and column, not at
// this library (docs/comptime.md §7).
#[comptime]
#[intrinsic]
pub fn error_at(sp: Span, msg: &[u8]) -> never

// The same, with a note at a second span.
#[comptime]
#[intrinsic]
pub fn error_note(sp: Span, msg: &[u8], at: Span, note: &[u8]) -> never

// A message being put together; cut at 240 bytes.
pub struct Msg {
    pub s: [u8; ..240],
}

#[comptime]
pub fn msg(text: &[u8]) -> Msg {
    var m = Msg { s: [] }
    put(&mut m, text)
    m
}

#[comptime]
pub fn put(m: &mut Msg, text: &[u8]) {
    for c in text {
        m.s.push(c)
    }
}

#[comptime]
pub fn put_num(m: &mut Msg, v: u64) {
    var digits: [u8; ..20] = []
    var x = v
    loop {
        digits.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var i = digits.len()
    while i > 0 {
        i -= 1
        m.s.push(digits[i])
    }
}

// "'name'"
#[comptime]
pub fn put_name(m: &mut Msg, name: &[u8]) {
    m.s.push(b'\'')
    put(m, name)
    m.s.push(b'\'')
}

#[comptime]
pub fn fail(sp: Span, m: &Msg) -> never {
    error_at(sp, &m.s)
}

// ---- tokens ----------------------------------------------------------------

#[comptime]
pub fn same(a: &[u8], b: &[u8]) -> bool {
    a == b
}

#[comptime]
pub fn is_punct(t: &Token, p: &[u8]) -> bool {
    t.kind == Kind.Punct && same(&t.text, p)
}

#[comptime]
pub fn is_word(t: &Token, w: &[u8]) -> bool {
    t.kind == Kind.Ident && same(&t.text, w)
}

#[comptime]
pub fn is_keyword(t: &Token, w: &[u8]) -> bool {
    t.kind == Kind.Keyword && same(&t.text, w)
}

// How a token reads in a message: "'wait'", "end of line", "'}'".
#[comptime]
pub fn put_token(m: &mut Msg, t: &Token) {
    match t.kind {
        Kind.Newline => put(m, "end of line"),
        Kind.End => put(m, "'}'"),
        _ => put_name(m, &t.text),
    }
}
