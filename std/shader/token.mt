// std.shader: what the compiler hands the lane parser (docs/shader.md §5).
//
// For each `shader NAME { ... }` the compiler parses the binding lines
// and the stage headers, because the type checker needs the bindings'
// types and the stages' inputs, and hands this module the rest as values:
// a Header (ast.mt) and the stage bodies' tokens, one [Token] with an End
// token after each body. parse() (parse.mt) turns them into the lane AST,
// at compile time. Nothing here is ever compiled to code: every function
// is #[comptime].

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
    Ident,     // a name
    Keyword,   // let, var, if, for, match, return, true, ... (text says which)
    Int,       // an integer literal; value
    Float,     // a decimal literal; value: its nearest f32's bits; frac, scale: its digits
    Literal,   // any other literal (a string, a byte): never valid here
    Punct,     // an operator or bracket; text says which
    End,       // after a stage's last token, at its closing brace
}

pub struct Token {
    pub kind: Kind,
    pub text: [u8; ..40],   // the source text
    pub value: u64,         // Int: the value; Float: the nearest f32's IEEE bits
    pub frac: u64,          // Float: its digits as an integer (21.5: 215)
    pub scale: u8,          // Float: how many of them follow the point (21.5: 1)
    pub sp: Span,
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
        if m.s.len() < 240 {
            m.s.push(c)
        }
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
        if m.s.len() < 240 {
            m.s.push(digits[i])
        }
    }
}

// "'name'"
#[comptime]
pub fn put_name(m: &mut Msg, name: &[u8]) {
    put(m, "'")
    put(m, name)
    put(m, "'")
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

// How a token reads in a message: "'let'", "end of line", "'}'".
#[comptime]
pub fn put_token(m: &mut Msg, t: &Token) {
    match t.kind {
        Kind.Newline => put(m, "end of line"),
        Kind.End => put(m, "'}'"),
        _ => put_name(m, &t.text),
    }
}
