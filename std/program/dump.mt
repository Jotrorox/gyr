// std.program: the text of a Body, as `mote check --programs` prints it
// under the header lines (docs/program.md §6). One line a statement:
//
//     CYCLES  @LINE:COL  STATEMENT
//
// the cycles right-aligned in 9 columns (`3`, `2..5`, `1..` for no upper
// bound), the position padded to 9, the statement indented two spaces a
// level. A forever loop's cycles are one iteration's. The last line is
// the body's total.

// What dump writes into; the compiler prints it.
pub type Text = [u8; ..16384]

#[comptime]
pub fn dump(h: &Header, b: &Body, out: &mut Text) {
    put_lines(h, b, b.top, 0, out)
    put_cycles(out, b.cycles, b.max)
    put_text(out, "  total\n")
}

#[comptime]
fn put_text(o: &mut Text, s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

#[comptime]
fn put_spaces(o: &mut Text, n: usize) {
    for _ in 0..n {
        o.push(b' ')
    }
}

// The decimal digits of v.
#[comptime]
fn digits(v: u64) -> [u8; ..20] {
    var d: [u8; ..20] = []
    var x = v
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var r: [u8; ..20] = []
    var i = d.len()
    while i > 0 {
        i -= 1
        r.push(d[i])
    }
    r
}

#[comptime]
fn put_dec(o: &mut Text, v: u64) {
    put_text(o, &digits(v))
}

// The cycles column: 9 wide, right-aligned.
#[comptime]
fn put_cycles(o: &mut Text, lo: u32, hi: u32) {
    var c: [u8; ..24] = []
    for d in digits(lo as u64) {
        c.push(d)
    }
    if hi != lo {
        c.push(b'.')
        c.push(b'.')
        if hi != UNBOUNDED {
            for d in digits(hi as u64) {
                c.push(d)
            }
        }
    }
    if c.len() < 9 {
        put_spaces(o, 9 - c.len())
    }
    put_text(o, &c)
}

// "  @7:9     ", or blanks when there is no position.
#[comptime]
fn put_at(o: &mut Text, sp: Span) {
    put_text(o, "  ")
    var c: [u8; ..24] = []
    c.push(b'@')
    for d in digits(sp.line as u64) {
        c.push(d)
    }
    c.push(b':')
    for d in digits(sp.col as u64) {
        c.push(d)
    }
    put_text(o, &c)
    if c.len() < 9 {
        put_spaces(o, 9 - c.len())
    }
}

#[comptime]
fn put_lines(h: &Header, b: &Body, blk: Block, depth: usize, o: &mut Text) {
    var k: u16 = 0
    while k < blk.len {
        let i = b.kids[(blk.first + k) as usize] as usize
        put_line(h, b, i, depth, o)
        k += 1
    }
}

#[comptime]
fn put_line(h: &Header, b: &Body, i: usize, depth: usize, o: &mut Text) {
    let st = b.stmts[i]
    put_cycles(o, st.cycles, st.max)
    put_at(o, st.sp)
    put_spaces(o, depth * 2)
    match st.s {
        S.Let(v, e) => {
            put_text(o, "let ")
            put_text(o, &b.vars[v as usize].name)
            put_text(o, " = ")
            put_expr(h, b, e, true, o)
        }
        S.Set(place, e) => {
            match place {
                Place.Var(v) => put_text(o, &b.vars[v as usize].name),
                Place.Pins(g) => put_text(o, &h.pins[g as usize].name),
            }
            put_text(o, " = ")
            put_expr(h, b, e, true, o)
        }
        S.Push(s, e, bits) => {
            put_text(o, &h.streams[s as usize].name)
            put_text(o, ".push(")
            put_expr(h, b, e, true, o)
            put_text(o, ", ")
            put_dec(o, bits as u64)
            put_text(o, ")")
        }
        S.Wait(n, ns) => {
            put_text(o, "wait ")
            put_dec(o, n as u64)
            if ns != 0 {
                put_text(o, " (")
                put_dec(o, ns)
                put_text(o, " ns)")
            }
        }
        S.WaitPin(g, level) => {
            put_text(o, "wait ")
            put_text(o, &h.pins[g as usize].name)
            put_text(o, if level { " == 1" } else { " == 0" })
        }
        S.WaitIrq(n) => {
            put_text(o, "wait irq ")
            put_dec(o, n as u64)
        }
        S.Irq(op, n) => {
            put_text(o, match op {
                IrqOp.Set => "irq set ",
                IrqOp.Clear => "irq clear ",
                IrqOp.Wait => "irq wait ",
            })
            put_dec(o, n as u64)
        }
        S.Loop(body) => {
            put_text(o, "loop (forever: an iteration)\n")
            put_lines(h, b, body, depth + 1, o)
            return
        }
        S.Repeat(n, body) => {
            put_text(o, "loop ")
            put_dec(o, n as u64)
            put_text(o, "\n")
            put_lines(h, b, body, depth + 1, o)
            return
        }
        S.If(c, then, other) => {
            put_text(o, "if ")
            put_expr(h, b, c, true, o)
            put_text(o, "\n")
            put_lines(h, b, then, depth + 1, o)
            if other.len != 0 {
                put_spaces(o, 20 + depth * 2)
                put_text(o, "else\n")
                put_lines(h, b, other, depth + 1, o)
            }
            return
        }
        S.Asm(_, len) => {
            put_text(o, "asm { ")
            put_dec(o, len as u64)
            put_text(o, " tokens }")
        }
    }
    put_text(o, "\n")
}

#[comptime]
fn put_expr(h: &Header, b: &Body, i: u16, top: bool, o: &mut Text) {
    match b.exprs[i as usize].e {
        E.Int(v) => put_dec(o, v as u64),
        E.Var(v) => put_text(o, &b.vars[v as usize].name),
        E.Pin(g) => put_text(o, &h.pins[g as usize].name),
        E.Next(s, n) => {
            put_text(o, &h.streams[s as usize].name)
            put_text(o, ".next(")
            put_dec(o, n as u64)
            put_text(o, ")")
        }
        E.Unary(u, a) => {
            put_text(o, match u {
                Un.Not => "!",
                Un.Inv => "~",
                Un.Neg => "-",
            })
            put_expr(h, b, a, false, o)
        }
        E.Binary(op, l, r) => {
            if !top {
                put_text(o, "(")
            }
            put_expr(h, b, l, false, o)
            put_text(o, match op {
                Bin.Add => " + ",
                Bin.Sub => " - ",
                Bin.And => " & ",
                Bin.Or => " | ",
                Bin.Xor => " ^ ",
                Bin.Shl => " << ",
                Bin.Shr => " >> ",
                Bin.Eq => " == ",
                Bin.Ne => " != ",
            })
            put_expr(h, b, r, false, o)
            if !top {
                put_text(o, ")")
            }
        }
    }
}
