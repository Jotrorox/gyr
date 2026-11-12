// What `mote check --programs` prints of a lowered program under its
// sequence AST (docs/program.md §12.5): each word with its pioasm text,
// as the simulator's pio_disasm writes it, the four configuration
// registers with what they say, what load does, and the place.

use std.program.{Header, Text, Dir}

#[comptime]
fn out(o: &mut Text, s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

#[comptime]
fn dec(o: &mut Text, v: u32) {
    var d: [u8; ..10] = []
    var x = v
    loop {
        d.push(b'0' + (x % 10) as u8)
        x = x / 10
        if x == 0 {
            break
        }
    }
    var i = d.len()
    while i > 0 {
        i -= 1
        o.push(d[i])
    }
}

#[comptime]
fn hex(o: &mut Text, v: u32, digits: u32) {
    var k = digits
    while k > 0 {
        k -= 1
        let d = ((v >> (4 * k)) & 15) as u8
        o.push(if d < 10 { b'0' + d } else { b'a' + d - 10 })
    }
}

// An operand by its code: the names of in's sources, out's destinations
// and so on, in the order of their codes (src: 0 in, 1 out, 2 mov's
// destination, 3 mov's source, 4 set's destination). False for a
// reserved code.
#[comptime]
fn operand(o: &mut Text, which: u8, c: u16) -> bool {
    if c == 0 {
        out(o, "pins")
    } else if c == 1 {
        out(o, "x")
    } else if c == 2 {
        out(o, "y")
    } else if c == 3 && which != 2 && which != 4 {
        out(o, "null")
    } else if c == 4 && (which == 1 || which == 4) {
        out(o, "pindirs")
    } else if c == 4 && which == 2 {
        out(o, "exec")
    } else if c == 5 && (which == 1 || which == 2) {
        out(o, "pc")
    } else if c == 5 && which == 3 {
        out(o, "status")
    } else if c == 6 && which != 4 {
        out(o, "isr")
    } else if c == 7 && which == 1 {
        out(o, "exec")
    } else if c == 7 && which != 4 {
        out(o, "osr")
    } else {
        return false
    }
    true
}

#[comptime]
fn cond_text(o: &mut Text, a: u16) {
    match a {
        1 => out(o, "!x, "),
        2 => out(o, "x--, "),
        3 => out(o, "!y, "),
        4 => out(o, "y--, "),
        5 => out(o, "x!=y, "),
        6 => out(o, "pin, "),
        7 => out(o, "!osre, "),
        _ => {}
    }
}

#[comptime]
fn name(o: &mut Text, h: &Header, g: u8) {
    out(o, &h.pins[g as usize].name)
}

// ", " between items of a list, first before the first.
#[comptime]
fn sep(o: &mut Text, n: u32, first: &[u8]) -> u32 {
    out(o, if n == 0 { first } else { ", " })
    n + 1
}

#[comptime]
fn role(o: &mut Text, h: &Header, g: u8, what: &[u8], n: u32) -> u32 {
    if g == NONE {
        return n
    }
    let k = sep(o, n, "  ")
    out(o, what)
    name(o, h, g)
    k
}

// The pioasm text of word w, pio_disasm's: the instruction, ` side N`
// when side-set drives, ` [N]` for a delay; `.word 0xNNNN` for a word
// the datasheet reserves.
#[comptime]
pub fn disasm(o: &mut Text, w: u16, side_bits: u8, opt: bool) {
    let a = (w >> 5) & 7
    let idx = w & 31
    let n = if idx == 0 { 32 } else { idx as u32 }
    var ok = true
    match w >> 13 {
        0 => {
            out(o, "jmp ")
            cond_text(o, a)
            dec(o, idx as u32)
        }
        1 => {
            if a & 3 == 3 || (a & 3 == 2 && idx & 8 != 0) {
                ok = false
            } else {
                out(o, "wait ")
                dec(o, (a >> 2) as u32)
                if a & 3 == 2 {
                    out(o, " irq ")
                    dec(o, (idx & 7) as u32)
                    if idx & 0x10 != 0 {
                        out(o, " rel")
                    }
                } else {
                    out(o, if a & 3 == 0 { " gpio " } else { " pin " })
                    dec(o, idx as u32)
                }
            }
        }
        2 => {
            if a == 4 || a == 5 {
                ok = false
            } else {
                out(o, "in ")
                let _ = operand(o, 0, a)
                out(o, ", ")
                dec(o, n)
            }
        }
        3 => {
            out(o, "out ")
            let _ = operand(o, 1, a)
            out(o, ", ")
            dec(o, n)
        }
        4 => {
            if idx != 0 {
                ok = false
            } else {
                out(o, if a & 4 != 0 { "pull" } else { "push" })
                if a & 2 != 0 {
                    out(o, if a & 4 != 0 { " ifempty" } else { " iffull" })
                }
                out(o, if a & 1 != 0 { " block" } else { " noblock" })
            }
        }
        5 => {
            let op = (w >> 3) & 3
            let src = w & 7
            if a == 3 || src == 4 || op == 3 {
                ok = false
            } else if a == 2 && op == 0 && src == 2 {
                out(o, "nop")
            } else {
                out(o, "mov ")
                let _ = operand(o, 2, a)
                out(o, ", ")
                if op == 1 {
                    out(o, "~")
                } else if op == 2 {
                    out(o, "::")
                }
                let _ = operand(o, 3, src)
            }
        }
        6 => {
            if a & 4 != 0 || idx & 8 != 0 {
                ok = false
            } else {
                out(o, "irq ")
                out(o, if a & 2 != 0 { "clear " } else if a & 1 != 0 { "wait " } else { "nowait " })
                dec(o, (idx & 7) as u32)
                if idx & 0x10 != 0 {
                    out(o, " rel")
                }
            }
        }
        _ => {
            if a == 3 || a > 4 {
                ok = false
            } else {
                out(o, "set ")
                let _ = operand(o, 4, a)
                out(o, ", ")
                dec(o, idx as u32)
            }
        }
    }
    if !ok {
        out(o, ".word 0x")
        hex(o, w as u32, 4)
        return
    }
    let sc = if side_bits > 5 { 5 } else { side_bits }
    let en: u8 = if opt { 1 } else { 0 }
    let dbits = 5 - sc
    let f = ((w >> 8) & 31) as u32
    let delay = f & (((1 as u32) << dbits) - 1)
    let sv = f >> dbits
    if sc > 0 && (en == 0 || (sv >> (sc - 1)) & 1 != 0) && sc > en {
        out(o, " side ")
        dec(o, sv & (((1 as u32) << (sc - en)) - 1))
    }
    if delay != 0 {
        out(o, " [")
        dec(o, delay)
        out(o, "]")
    }
}

// The engine's lines of `mote check --programs` (docs/program.md §12.5).
#[comptime]
pub fn dump(h: &Header, img: &Image, at: &Placement, o: &mut Text) {
    out(o, "  pio: ")
    dec(o, img.len as u32)
    out(o, if img.len == 1 { " instruction" } else { " instructions" })
    out(o, ", wrap ")
    dec(o, img.wrap_target as u32)
    out(o, "..")
    dec(o, img.wrap as u32)
    if img.origin != NONE {
        out(o, ", origin ")
        dec(o, img.origin as u32)
    }
    if img.side_bits > 0 {
        out(o, ", side-set ")
        dec(o, (img.side_bits - (if img.side_opt { 1 } else { 0 })) as u32)
        if img.side_opt {
            out(o, " opt")
        }
        if img.side_pindirs {
            out(o, " pindirs")
        }
    }
    out(o, "\n")
    for i in 0..img.len as usize {
        out(o, "    ")
        if i < 10 {
            out(o, " ")
        }
        dec(o, i as u32)
        out(o, "  ")
        hex(o, img.words[i] as u32, 4)
        out(o, "  ")
        disasm(o, img.words[i], img.side_bits, img.side_opt)
        if i == img.wrap_target as usize && img.wrap_target != 0 {
            out(o, "    ; wrap_target")
        }
        if i == img.wrap as usize && i + 1 != img.len as usize {
            out(o, "    ; wrap")
        }
        out(o, "\n")
    }
    let d = img.clkdiv
    out(o, "  CLKDIV    0x")
    hex(o, d, 8)
    out(o, "  ")
    let int = if d >> 16 == 0 { 65536 } else { d >> 16 }
    dec(o, int)
    if (d >> 8) & 255 != 0 {
        out(o, " + ")
        dec(o, (d >> 8) & 255)
        out(o, "/256")
    }
    if h.clock != 0 {
        out(o, ": ")
        dec(o, h.clock)
        out(o, " Hz from ")
    } else {
        out(o, ": clk_sys, ")
    }
    dec(o, clk_sys())
    out(o, " Hz\n")
    out(o, "  EXECCTRL  0x")
    hex(o, img.execctrl, 8)
    out(o, "  wrap ")
    dec(o, img.wrap as u32)
    out(o, " -> ")
    dec(o, img.wrap_target as u32)
    if img.side_opt {
        out(o, ", side_en")
    }
    if img.side_pindirs {
        out(o, ", side_pindir")
    }
    if img.jmp_group != NONE {
        out(o, ", jmp_pin ")
        name(o, h, img.jmp_group)
    }
    out(o, "\n  SHIFTCTRL 0x")
    let s = img.shiftctrl
    hex(o, s, 8)
    for k in 0..h.streams.len() {
        let st = &h.streams[k]
        out(o, if k == 0 { "  " } else { ", " })
        out(o, &st.name)
        if st.dir == Dir.In {
            out(o, ": autopull ")
            dec(o, st.count as u32)
            out(o, if (s >> 19) & 1 != 0 { " right" } else { " left" })
        } else {
            out(o, ": autopush ")
            dec(o, st.count as u32)
            out(o, if (s >> 18) & 1 != 0 { " right" } else { " left" })
        }
        if img.adj[k] != 0 {
            out(o, if st.dir == Dir.In { " (word << " } else { " (word >> " })
            dec(o, img.adj[k] as u32)
            out(o, ")")
        }
    }
    if (s >> 30) & 1 != 0 {
        out(o, ", join tx")
    }
    if (s >> 31) & 1 != 0 {
        out(o, ", join rx")
    }
    out(o, "\n  PINCTRL   0x")
    hex(o, img.pinctrl, 8)
    var n: u32 = 0
    n = role(o, h, img.out_group, "out ", n)
    n = role(o, h, img.set_group, "set ", n)
    n = role(o, h, img.side_group, "side-set ", n)
    n = role(o, h, img.in_group, "in ", n)
    out(o, "\n  load      ")
    n = 0
    for g in 0..h.pins.len() {
        if (img.drive >> g as u8) & 1 != 0 {
            n = sep(o, n, "")
            name(o, h, g as u8)
            out(o, " out")
        }
    }
    if img.preset & 1 != 0 {
        n = sep(o, n, "")
        out(o, "x = ")
        dec(o, img.x)
    }
    if img.preset & 2 != 0 {
        n = sep(o, n, "")
        out(o, "y = ")
        dec(o, img.y)
    }
    for k in 0..img.ngpio as usize {
        n = sep(o, n, "")
        out(o, "word ")
        dec(o, (img.gpio[k] & 255) as u32)
        out(o, " waits on ")
        name(o, h, (img.gpio[k] >> 8) as u8)
    }
    if n == 0 {
        out(o, "nothing")
    }
    out(o, "\n  placed    ")
    if at.block == NONE {
        out(o, "nowhere: the program is not loaded\n")
    } else {
        out(o, "PIO")
        dec(o, at.block as u32)
        out(o, " machine ")
        dec(o, at.machine as u32)
        out(o, ", slots ")
        dec(o, at.offset as u32)
        out(o, "..")
        dec(o, (at.offset + img.len - 1) as u32)
        out(o, "\n")
    }
}
