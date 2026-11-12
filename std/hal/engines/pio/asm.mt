// `program NAME { asm { ... } }`: raw pioasm (docs/program.md §13), read
// from the body's tokens, which are Mote's: `x--` is two minus signs,
// `::` two colons, and a comment is `//`, or `;` to the end of the line.
// Every instruction of the RP2040's nine with its operands, `side N`
// and `[delay]` in either order, labels (`public` allowed), and the
// directives .program, .side_set N [opt] [pindirs], .wrap_target, .wrap,
// .origin N, .define [public] NAME EXPR and .word EXPR. Values are
// integers, defined names and expressions of them (+ - * / << >> & | ^
// ~, unary -, parentheses). Errors are at the token.

use std.program.{Header, Dir, Token, Kind, Span, Msg, msg, put, put_num, put_name, put_token, fail, error_at, is_punct, is_word, is_keyword, same}

const MAX_WORDS: usize = 32
const MAX_LABELS: usize = 64
const MAX_DEFINES: usize = 32

struct Name {
    name: [u8; ..32],
    value: u32,
    sp: Span,
}

struct As {
    pos: usize,
    end: usize,
    w: [u16; ..MAX_WORDS],
    target: [u16; ..MAX_WORDS],   // a jump's label token, NOTARGET when its address is in w
    side: [u8; ..MAX_WORDS],      // the side value given (NOSIDE: none)
    dly: [u8; ..MAX_WORDS],
    wsp: [Span; ..MAX_WORDS],
    labels: [Name; ..MAX_LABELS],
    defines: [Name; ..MAX_DEFINES],
    side_count: u8,               // .side_set's count, without the enable bit
    opt: bool,
    pindirs: bool,
    wrap_target: u8,
    wrap: u8,
    wrap_set: bool,
    origin: u8,
    nest: u32,
}

const NOTARGET: u16 = 0xFFFF
#[comptime]
fn tok(a: &As, t: &[Token]) -> Token {
    if a.pos >= a.end { t[a.end] } else { t[a.pos] }
}

// The end of a line: a newline, the asm block's end, or `;` and the
// rest of the line.
#[comptime]
fn at_eol(a: &As, t: &[Token]) -> bool {
    a.pos >= a.end || t[a.pos].kind == Kind.Newline || is_punct(&t[a.pos], ";")
}

#[comptime]
fn eol(a: &mut As, t: &[Token]) {
    if !at_eol(a, t) {
        var m = msg("expected the end of the line, found ")
        put_token(&mut m, &tok(a, t))
        fail(tok(a, t).sp, &m)
    }
    while a.pos < a.end && t[a.pos].kind != Kind.Newline {
        a.pos += 1
    }
}

#[comptime]
fn word_is(t: &Token, w: &[u8]) -> bool {
    (t.kind == Kind.Ident || t.kind == Kind.Keyword) && same(&t.text, w)
}

#[comptime]
fn expect_word(a: &mut As, t: &[Token], what: &[u8], one_of: &[u8]) -> Token {
    let k = tok(a, t)
    if k.kind != Kind.Ident && k.kind != Kind.Keyword {
        var m = msg("expected ")
        put(&mut m, what)
        put(&mut m, " (")
        put(&mut m, one_of)
        put(&mut m, "), found ")
        put_token(&mut m, &k)
        fail(k.sp, &m)
    }
    a.pos += 1
    k
}

#[comptime]
fn bad_word(k: &Token, what: &[u8], one_of: &[u8]) -> never {
    var m = msg("")
    put_name(&mut m, &k.text)
    put(&mut m, " is not ")
    put(&mut m, what)
    put(&mut m, ": one of ")
    put(&mut m, one_of)
    fail(k.sp, &m)
}

#[comptime]
fn comma(a: &mut As, t: &[Token]) {
    if a.pos < a.end && is_punct(&t[a.pos], ",") {
        a.pos += 1
    }
}

// ---- values ------------------------------------------------------------------------

#[comptime]
fn find(v: &[Name], name: &[u8]) -> usize {
    for i in 0..v.len() {
        if same(&v[i].name, name) {
            return i
        }
    }
    0xFFFF
}

#[comptime]
fn expr(a: &mut As, t: &[Token]) -> u32 {
    level(a, t, 0)
}

#[comptime]
fn bin_level(k: &Token) -> u8 {
    if k.kind != Kind.Punct {
        return 0xFF
    }
    let s = &k.text
    if same(s, "|") || same(s, "^") || same(s, "&") {
        return 0
    }
    if same(s, "<<") || same(s, ">>") {
        return 1
    }
    if same(s, "+") || same(s, "-") {
        return 2
    }
    if same(s, "*") || same(s, "/") {
        return 3
    }
    0xFF
}

#[comptime]
fn level(a: &mut As, t: &[Token], lvl: u8) -> u32 {
    if lvl == 4 {
        return unary(a, t)
    }
    var l = level(a, t, lvl + 1)
    while a.pos < a.end && bin_level(&t[a.pos]) == lvl {
        let op = t[a.pos]
        a.pos += 1
        let r = level(a, t, lvl + 1)
        let s = &op.text
        l = if same(s, "|") {
            l | r
        } else if same(s, "^") {
            l ^ r
        } else if same(s, "&") {
            l & r
        } else if same(s, "<<") {
            if r >= 32 { 0 } else { l << r }
        } else if same(s, ">>") {
            if r >= 32 { 0 } else { l >> r }
        } else if same(s, "+") {
            l +% r
        } else if same(s, "-") {
            l -% r
        } else if same(s, "*") {
            l *% r
        } else {
            if r == 0 {
                fail(op.sp, &msg("division by zero in a pioasm value"))
            }
            l / r
        }
    }
    l
}

#[comptime]
fn unary(a: &mut As, t: &[Token]) -> u32 {
    let k = tok(a, t)
    if a.pos < a.end && (is_punct(&k, "-") || is_punct(&k, "~") || is_punct(&k, "(")) {
        a.nest += 1
        if a.nest > 16 {
            fail(k.sp, &msg("a pioasm value nests deeper than 16"))
        }
    }
    if a.pos < a.end && is_punct(&k, "-") {
        a.pos += 1
        let v = 0 -% unary(a, t)
        a.nest -= 1
        return v
    }
    if a.pos < a.end && is_punct(&k, "~") {
        a.pos += 1
        let v = ~unary(a, t)
        a.nest -= 1
        return v
    }
    if a.pos < a.end && is_punct(&k, "(") {
        a.pos += 1
        let v = expr(a, t)
        if !is_punct(&tok(a, t), ")") {
            var m = msg("expected ')', found ")
            put_token(&mut m, &tok(a, t))
            fail(tok(a, t).sp, &m)
        }
        a.pos += 1
        a.nest -= 1
        return v
    }
    if a.pos < a.end && k.kind == Kind.Int {
        a.pos += 1
        if k.value > 0xFFFF_FFFF {
            fail(k.sp, &msg("a pioasm value has 32 bits"))
        }
        return k.value as u32
    }
    if a.pos < a.end && (k.kind == Kind.Ident || k.kind == Kind.Keyword) {
        let i = find(&a.defines, &k.text)
        if i == 0xFFFF {
            var m = msg("")
            put_name(&mut m, &k.text)
            put(&mut m, " is not defined: a value is a number, a .define'd name or an expression of them")
            fail(k.sp, &m)
        }
        a.pos += 1
        return a.defines[i].value
    }
    var m = msg("expected a value, found ")
    put_token(&mut m, &k)
    fail(k.sp, &m)
}

// A value from lo to hi, at the tokens it was read from.
#[comptime]
fn ranged(a: &mut As, t: &[Token], lo: u32, hi: u32, what: &[u8]) -> u32 {
    let at = tok(a, t).sp
    let v = expr(a, t)
    if v < lo || v > hi {
        var m = msg("")
        put(&mut m, what)
        put(&mut m, " is ")
        put_num(&mut m, lo as u64)
        put(&mut m, " to ")
        put_num(&mut m, hi as u64)
        put(&mut m, ", not ")
        put_num(&mut m, v as u64)
        fail(at, &m)
    }
    v
}

// ---- instructions --------------------------------------------------------------

#[comptime]
fn add(a: &mut As, w: u16, sp: Span) {
    if a.w.len() == MAX_WORDS {
        var m = msg("this asm block has more than ")
        put_num(&mut m, SLOTS as u64)
        put(&mut m, " instructions: a PIO block has ")
        put_num(&mut m, SLOTS as u64)
        put(&mut m, " instruction slots")
        fail(sp, &m)
    }
    a.w.push(w)
    a.target.push(NOTARGET)
    a.side.push(NOSIDE)
    a.dly.push(0)
    a.wsp.push(sp)
}

#[comptime]
fn reg_src(k: &Token, list: &[u8], allowed: u32, what: &[u8]) -> u16 {
    var c: u16 = 0xFF
    if word_is(k, "pins") {
        c = 0
    } else if word_is(k, "x") {
        c = 1
    } else if word_is(k, "y") {
        c = 2
    } else if word_is(k, "null") {
        c = 3
    } else if word_is(k, "pindirs") {
        c = 4
    } else if word_is(k, "pc") {
        c = 5
    } else if word_is(k, "isr") {
        c = 6
    } else if word_is(k, "osr") {
        c = 7
    }
    if c == 0xFF || (allowed & ((1 as u32) << c)) == 0 {
        bad_word(k, what, list)
    }
    c
}

#[comptime]
fn instruction(a: &mut As, t: &[Token], k: Token) {
    let sp = k.sp
    if word_is(&k, "nop") {
        add(a, NOP_WORD, sp)
    } else if word_is(&k, "jmp") {
        var c: u16 = 0
        let n = tok(a, t)
        if is_punct(&n, "!") {
            a.pos += 1
            let r = expect_word(a, t, "a condition", "!x, !y, !osre")
            c = if word_is(&r, "x") { 1 } else if word_is(&r, "y") { 3 } else if word_is(&r, "osre") { 7 } else {
                bad_word(&r, "a condition", "!x, x--, !y, y--, x!=y, pin, !osre")
            }
        } else if (word_is(&n, "x") || word_is(&n, "y")) && a.pos + 2 < a.end &&
            is_punct(&t[a.pos + 1], "-") && is_punct(&t[a.pos + 2], "-") {
            c = if word_is(&n, "x") { 2 } else { 4 }
            a.pos += 3
        } else if word_is(&n, "x") && a.pos + 2 < a.end && is_punct(&t[a.pos + 1], "!=") &&
            word_is(&t[a.pos + 2], "y") {
            c = 5
            a.pos += 3
        } else if word_is(&n, "pin") {
            c = 6
            a.pos += 1
        }
        comma(a, t)
        let target = tok(a, t)
        add(a, ins(JMP, c, 0), sp)
        let i = a.w.len() - 1
        if target.kind == Kind.Int || is_punct(&target, "(") || is_punct(&target, "-") ||
            find(&a.defines, &target.text) != 0xFFFF {
            let v = ranged(a, t, 0, 31, "a jump's target")
            a.w[i] = a.w[i] | v as u16
        } else if target.kind == Kind.Ident || target.kind == Kind.Keyword {
            a.target[i] = a.pos as u16
            a.pos += 1
        } else {
            var m = msg("expected a label or an address after 'jmp', found ")
            put_token(&mut m, &target)
            fail(target.sp, &m)
        }
    } else if word_is(&k, "wait") {
        var pol: u16 = 1
        if tok(a, t).kind == Kind.Int || is_punct(&tok(a, t), "(") {
            pol = ranged(a, t, 0, 1, "a wait's polarity") as u16
        }
        let src = expect_word(a, t, "a wait's source", "gpio, pin, irq")
        if word_is(&src, "gpio") || word_is(&src, "pin") {
            comma(a, t)
            let n = ranged(a, t, 0, 31, if word_is(&src, "gpio") { "a GPIO" } else { "a pin" })
            add(a, ins(WAIT, pol << 2 | (if word_is(&src, "gpio") { 0 } else { 1 }), n as u16), sp)
        } else if word_is(&src, "irq") {
            comma(a, t)
            let n = ranged(a, t, 0, 7, "an irq number")
            var rel: u16 = 0
            if word_is(&tok(a, t), "rel") {
                rel = 0x10
                a.pos += 1
            }
            add(a, ins(WAIT, pol << 2 | 2, n as u16 | rel), sp)
        } else {
            bad_word(&src, "a wait's source", "gpio, pin, irq")
        }
    } else if word_is(&k, "in") {
        let s = expect_word(a, t, "a source", "pins, x, y, null, isr, osr")
        let src = reg_src(&s, "pins, x, y, null, isr, osr", 0xCF, "a source of 'in'")
        comma(a, t)
        let n = ranged(a, t, 1, 32, "a bit count")
        add(a, ins(IN, src, (n % 32) as u16), sp)
    } else if word_is(&k, "out") {
        let d = expect_word(a, t, "a destination", "pins, x, y, null, pindirs, pc, isr, exec")
        let dst = if word_is(&d, "exec") { 7 } else {
            reg_src(&d, "pins, x, y, null, pindirs, pc, isr, exec", 0x7F, "a destination of 'out'")
        }
        comma(a, t)
        let n = ranged(a, t, 1, 32, "a bit count")
        add(a, ins(OUT, dst, (n % 32) as u16), sp)
    } else if word_is(&k, "push") || word_is(&k, "pull") {
        let pull = word_is(&k, "pull")
        var cond = false
        var block = true
        while !at_eol(a, t) && (word_is(&tok(a, t), "iffull") || word_is(&tok(a, t), "ifempty") ||
            word_is(&tok(a, t), "block") || word_is(&tok(a, t), "noblock")) {
            let o = tok(a, t)
            if word_is(&o, "iffull") || word_is(&o, "ifempty") {
                if word_is(&o, "iffull") == pull {
                    var m = msg("")
                    put_name(&mut m, &o.text)
                    put(&mut m, if pull { " belongs to push; pull takes ifempty" } else { " belongs to pull; push takes iffull" })
                    fail(o.sp, &m)
                }
                cond = true
            } else {
                block = word_is(&o, "block")
            }
            a.pos += 1
        }
        let bits: u16 = (if pull { 4 } else { 0 }) | (if cond { 2 } else { 0 }) | (if block { 1 } else { 0 })
        add(a, ins(PUSHPULL, bits, 0), sp)
    } else if word_is(&k, "mov") {
        let d = expect_word(a, t, "a destination", "pins, x, y, exec, pc, isr, osr")
        let dst = if word_is(&d, "exec") { 4 } else if word_is(&d, "pindirs") {
            bad_word(&d, "a destination of 'mov'", "pins, x, y, exec, pc, isr, osr")
        } else {
            reg_src(&d, "pins, x, y, exec, pc, isr, osr", 0xE7, "a destination of 'mov'")
        }
        comma(a, t)
        var op: u16 = 0
        let o = tok(a, t)
        if is_punct(&o, "~") || is_punct(&o, "!") {
            op = 1
            a.pos += 1
        } else if is_punct(&o, ":") && a.pos + 1 < a.end && is_punct(&t[a.pos + 1], ":") {
            op = 2
            a.pos += 2
        }
        let s = expect_word(a, t, "a source", "pins, x, y, null, status, isr, osr")
        let src = if word_is(&s, "status") { 5 } else {
            reg_src(&s, "pins, x, y, null, status, isr, osr", 0xCF, "a source of 'mov'")
        }
        add(a, ins(MOV, dst, op << 3 | src), sp)
    } else if word_is(&k, "irq") {
        var bits: u16 = 0
        let o = tok(a, t)
        if word_is(&o, "set") || word_is(&o, "nowait") {
            a.pos += 1
        } else if word_is(&o, "wait") {
            bits = 1
            a.pos += 1
        } else if word_is(&o, "clear") {
            bits = 2
            a.pos += 1
        }
        let n = ranged(a, t, 0, 7, "an irq number")
        var rel: u16 = 0
        if word_is(&tok(a, t), "rel") {
            rel = 0x10
            a.pos += 1
        }
        add(a, ins(IRQ, bits, n as u16 | rel), sp)
    } else if word_is(&k, "set") {
        let d = expect_word(a, t, "a destination", "pins, x, y, pindirs")
        let dst = reg_src(&d, "pins, x, y, pindirs", 0x17, "a destination of 'set'")
        comma(a, t)
        let v = ranged(a, t, 0, 31, "a set's value")
        add(a, ins(SET, dst, v as u16), sp)
    } else {
        bad_word(&k, "a pioasm instruction", "jmp, wait, in, out, push, pull, mov, irq, set, nop")
    }
    // side N and [delay], in either order
    let i = a.w.len() - 1
    var sides = false
    var delays = false
    loop {
        let n = tok(a, t)
        if !sides && word_is(&n, "side") && a.pos < a.end {
            if a.side_count == 0 {
                fail(n.sp, &msg("'side' needs a .side_set directive before the first instruction"))
            }
            a.pos += 1
            let v = ranged(a, t, 0, ((1 as u32) << a.side_count) - 1, "the side-set value")
            a.side[i] = v as u8
            sides = true
        } else if !delays && is_punct(&n, "[") && a.pos < a.end {
            a.pos += 1
            let bits = a.side_count + (if a.opt { 1 } else { 0 })
            let v = ranged(a, t, 0, ((1 as u32) << (5 - bits)) - 1, "the delay")
            if !is_punct(&tok(a, t), "]") {
                var m = msg("expected ']', found ")
                put_token(&mut m, &tok(a, t))
                fail(tok(a, t).sp, &m)
            }
            a.pos += 1
            a.dly[i] = v as u8
            delays = true
        } else {
            break
        }
    }
    if a.side_count > 0 && !a.opt && !sides {
        fail(sp, &msg("this instruction needs 'side N': the .side_set is not opt"))
    }
}

// ---- lines and directives -------------------------------------------------------

#[comptime]
fn directive(h: &Header, a: &mut As, t: &[Token]) {
    a.pos += 1
    let d = expect_word(a, t, "a directive", ".program, .side_set, .wrap_target, .wrap, .origin, .define, .word")
    if word_is(&d, "program") {
        let _ = expect_word(a, t, "the program's name", "a name")
    } else if word_is(&d, "side_set") {
        if a.w.len() != 0 {
            fail(d.sp, &msg(".side_set comes before the first instruction"))
        }
        a.side_count = ranged(a, t, 1, 5, "a side-set count") as u8
        loop {
            let o = tok(a, t)
            if word_is(&o, "opt") {
                a.opt = true
            } else if word_is(&o, "pindirs") {
                a.pindirs = true
            } else {
                break
            }
            a.pos += 1
        }
        if a.opt && a.side_count > 4 {
            fail(d.sp, &msg("an optional side-set takes at most 4 bits (the fifth is its enable)"))
        }
    } else if word_is(&d, "wrap_target") {
        a.wrap_target = a.w.len() as u8
    } else if word_is(&d, "wrap") {
        if a.w.len() == 0 {
            fail(d.sp, &msg(".wrap comes after an instruction"))
        }
        a.wrap = (a.w.len() - 1) as u8
        a.wrap_set = true
    } else if word_is(&d, "origin") {
        a.origin = ranged(a, t, 0, 31, "an origin") as u8
    } else if word_is(&d, "define") {
        var n = expect_word(a, t, "a name", "a name")
        if word_is(&n, "public") && !at_eol(a, t) {
            n = expect_word(a, t, "a name", "a name")
        }
        if find(&a.defines, &n.text) != 0xFFFF {
            var m = msg("")
            put_name(&mut m, &n.text)
            put(&mut m, " is defined twice")
            fail(n.sp, &m)
        }
        if a.defines.len() == MAX_DEFINES {
            fail(n.sp, &msg("this asm block has more than 32 .define's"))
        }
        let v = expr(a, t)
        let _ = a.defines.push(Name { name: n.text, value: v, sp: n.sp })
    } else if word_is(&d, "word") {
        let v = ranged(a, t, 0, 0xFFFF, "a .word")
        add(a, v as u16, d.sp)
    } else {
        bad_word(&d, "a directive", ".program, .side_set, .wrap_target, .wrap, .origin, .define, .word")
    }
}

#[comptime]
fn line(h: &Header, a: &mut As, t: &[Token]) {
    let k = t[a.pos]
    if is_punct(&k, ".") {
        directive(h, a, t)
        return
    }
    var first = k
    // a label: [public] NAME ':'
    var n: usize = 1
    if word_is(&k, "public") && a.pos + 1 < a.end && t[a.pos + 1].kind == Kind.Ident {
        n = 2
    }
    if a.pos + n < a.end && is_punct(&t[a.pos + n], ":") &&
        !(a.pos + n + 1 < a.end && is_punct(&t[a.pos + n + 1], ":")) {
        let l = t[a.pos + n - 1]
        if find(&a.labels, &l.text) != 0xFFFF {
            var m = msg("the label ")
            put_name(&mut m, &l.text)
            put(&mut m, " is defined twice")
            fail(l.sp, &m)
        }
        if a.labels.len() == MAX_LABELS {
            fail(l.sp, &msg("this asm block has more than 64 labels"))
        }
        a.labels.push(Name { name: l.text, value: a.w.len() as u32, sp: l.sp })
        a.pos += n + 1
        if at_eol(a, t) {
            return
        }
        first = t[a.pos]
    }
    if first.kind != Kind.Ident && first.kind != Kind.Keyword {
        var m = msg("expected a pioasm instruction, a label or a directive, found ")
        put_token(&mut m, &first)
        fail(first.sp, &m)
    }
    a.pos += 1
    instruction(a, t, first)
}

// The asm block's tokens toks[first .. first + len) into img: the words,
// the wrap, the origin and the side-set; the pin groups are the header's
// first out (or inout) group for OUT, SET and side-set, its first in (or
// inout) group for IN, WAIT PIN and JMP PIN.
#[comptime]
pub fn assemble(h: &Header, toks: &[Token], first: usize, len: usize, at: Span, img: &mut Image) {
    var a = As {
        pos: first,
        end: first + len,
        w: [],
        target: [],
        side: [],
        dly: [],
        wsp: [],
        labels: [],
        defines: [],
        side_count: 0,
        opt: false,
        pindirs: false,
        wrap_target: 0,
        wrap: 0,
        wrap_set: false,
        origin: NONE,
        nest: 0,
    }
    while a.pos < a.end {
        if at_eol(&a, toks) {
            if a.pos < a.end && is_punct(&toks[a.pos], ";") {
                eol(&mut a, toks)
            }
            a.pos += 1
            continue
        }
        line(h, &mut a, toks)
        eol(&mut a, toks)
    }
    if a.w.len() == 0 {
        fail(at, &msg("this asm block has no instructions"))
    }
    let bits = if a.side_count == 0 { 0 } else { a.side_count + (if a.opt { 1 } else { 0 }) }
    let dbits = 5 - bits
    for i in 0..a.w.len() {
        var w = a.w[i]
        if a.target[i] != NOTARGET {
            let k = toks[a.target[i] as usize]
            let l = find(&a.labels, &k.text)
            if l == 0xFFFF {
                var m = msg("no label ")
                put_name(&mut m, &k.text)
                put(&mut m, " in this asm block")
                fail(k.sp, &m)
            }
            w = w | a.labels[l].value as u16
        }
        var f = a.dly[i] as u16
        if a.side[i] != NOSIDE {
            f = f | (a.side[i] as u16) << dbits
            if a.opt {
                f = f | 0x10
            }
        }
        img.words[i] = w | f << 8
    }
    let n = a.w.len()
    img.len = n as u8
    img.wrap_target = a.wrap_target
    img.wrap = if a.wrap_set { a.wrap } else { (n - 1) as u8 }
    if a.wrap_target as usize >= n {
        fail(at, &msg(".wrap_target is after the last instruction"))
    }
    img.origin = a.origin
    if a.origin != NONE && a.origin as usize + n > SLOTS as usize {
        fail(at, &msg("the program does not fit after its .origin in a PIO block's 32 slots"))
    }
    img.side_bits = bits
    img.side_opt = a.opt
    img.side_pindirs = a.pindirs
    var outg = NONE
    var ing = NONE
    for g in 0..h.pins.len() {
        if h.pins[g].dir != Dir.In && outg == NONE {
            outg = g as u8
        }
        if h.pins[g].dir != Dir.Out && ing == NONE {
            ing = g as u8
        }
    }
    if ing == NONE {
        ing = outg
    }
    img.out_group = outg
    img.set_group = if outg != NONE && h.pins[outg as usize].count <= 5 { outg } else { NONE }
    img.side_group = if bits > 0 { outg } else { NONE }
    img.in_group = ing
    img.jmp_group = ing
}
