// What `mote check --programs` prints of a program the cpu engine lowers
// (docs/program.md §17.7): the routine's size and timing, then the cycle
// contract, one line per pin event: where it is, its program cycle in its
// region, the core cycles from the region's start it must come at, and the
// halfword of its instruction.

use std.program.{Header, Body, Text}

#[comptime]
fn out(o: &mut Text, s: &[u8]) {
    for c in s {
        o.push(c)
    }
}

#[comptime]
fn dec(o: &mut Text, v: u64) {
    var d: [u8; ..20] = []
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
fn rdec(o: &mut Text, v: u64, w: u32) {
    var n: u32 = 1
    var x = v
    while x >= 10 {
        x = x / 10
        n += 1
    }
    while n < w {
        o.push(b' ')
        n += 1
    }
    dec(o, v)
}

#[comptime]
fn ratio(o: &mut Text, hz: u64, clk: u64) {
    dec(o, hz / clk)
    var r = hz % clk
    if r != 0 {
        o.push(b'.')
        var k: u8 = 0
        while r != 0 && k < 3 {
            r = r * 10
            o.push(b'0' + (r / clk) as u8)
            r = r % clk
            k += 1
        }
    }
}

// The routine and its contract; with b, the walk is run again for it.
#[comptime]
pub fn dump(h: &Header, b: &Body, img: &Image, at: &Placement, o: &mut Text) {
    let g = gen(h, b)
    out(o, "  cpu: ")
    dec(o, (img.len as u64) * 2)
    out(o, " bytes of code at ")
    dec(o, img.hz as u64)
    out(o, " Hz (")
    ratio(o, g.hz, g.clk)
    out(o, if g.isr { " core cycles a program cycle), isr mode; keeps " } else { " core cycles a program cycle), a burst; keeps " })
    dec(o, img.regs as u64)
    out(o, if img.regs == 1 { " register, pushes " } else { " registers, pushes " })
    dec(o, img.stack as u64)
    out(o, " bytes\n")
    mode_line(h, &g, o)
    if g.ev.len() > 0 {
        out(o, "  contract   program  core  from its anchor (region start, loop head or exit)\n")
    }
    for k in 0..g.ev.len() {
        let e = &g.ev[k]
        out(o, "  @")
        var t: Text = []
        dec(&mut t, e.sp.line as u64)
        t.push(b':')
        dec(&mut t, e.sp.col as u64)
        out(o, &t)
        var n = t.len()
        while n < 8 {
            o.push(b' ')
            n += 1
        }
        rdec(o, e.te as u64, 7)
        rdec(o, e.want as u64, 6)
        out(o, if e.kind == EV_PASS { "  a pass" } else if e.read { "  read" } else { "  write" })
        let _ = o.push(b'\n')
    }
    out(o, "  placed     ")
    if at.block == NONE {
        out(o, "nowhere: the program is not loaded\n")
    } else {
        out(o, "cpu slot ")
        dec(o, at.machine as u64)
        let _ = o.push(b'\n')
    }
}

// Why the body runs as it does (docs/program.md §17.11): the selection's
// numbers, or mote.toml's word.
#[comptime]
pub fn mode_line(h: &Header, g: &Gen, o: &mut Text) {
    let s = &g.sel
    out(o, "  mode       ")
    if g.isr {
        out(o, "isr: ")
        if s.gap == UNSET {
            out(o, "no two pin events in a region")
        } else {
            out(o, "shortest gap ")
            dec(o, s.gap as u64)
            out(o, " cycles (@")
            dec(o, s.at.line as u64)
            o.push(b':')
            dec(o, s.at.col as u64)
            out(o, ")")
        }
        out(o, " >= minimum ")
        dec(o, s.min as u64)
        out(o, "; ")
        dec(o, g.dts.len() as u64)
        out(o, if g.dts.len() == 1 { " step" } else { " steps" })
        out(o, " in its table")
        if s.poll != 0 {
            out(o, "; a pin waited for polled every ")
            dec(o, s.poll as u64)
            out(o, " cycles")
        }
        if s.forced {
            out(o, " (mote.toml)")
        }
    } else if s.forced {
        out(o, "burst (mote.toml)")
    } else if s.why == WHY_TIMER {
        out(o, "burst: the part has no timer for isr mode")
    } else if s.why == WHY_GAP {
        out(o, "burst: shortest gap ")
        dec(o, s.why_n as u64)
        out(o, " cycles (@")
        dec(o, s.why_sp.line as u64)
        o.push(b':')
        dec(o, s.why_sp.col as u64)
        out(o, ") < isr minimum ")
        dec(o, s.min as u64)
    } else if s.why == WHY_POLL {
        out(o, "burst: a pin waited for at @")
        dec(o, s.why_sp.line as u64)
        o.push(b':')
        dec(o, s.why_sp.col as u64)
        out(o, " has its next event ")
        dec(o, s.why_n as u64)
        out(o, " cycles on, too soon to poll it from the timer")
    } else {
        out(o, "burst: a gap of ")
        dec(o, s.why_n as u64)
        out(o, " cycles is longer than the timer counts in isr mode")
    }
    o.push(b'\n')
}
