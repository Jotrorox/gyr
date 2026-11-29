// fmt.sink: format calls into any byte sink (docs/fmt.md §11.5), the
// standard output among them, with fmt.write's conversions, floats too.
//
//     use fmt.sink
//     use os.stdio
//     var out = stdio.stdout()
//     sink.print(&mut out, "{} of {} done, {} s\n", k, n, t)
//
// A sink is any type with a `write` of its own (Write); the text goes to
// it in pieces of at most CHUNK bytes as it is made, so a text of any
// length needs no buffer of its length.

use fmt
use fmt.float

// Where text goes: all of data, true; false when the sink failed (and
// what it took of data is unknown). Dispatch is static (docs/bytes.md
// §6.1): a type implements it with a `write` in its module.
pub trait Write {
    fn write(&mut self, data: &[u8]) -> bool
}

// The bytes a print collects before it hands them to its sink.
pub const CHUNK: usize = 128

// Where a print's format call writes: its sink and the bytes not yet
// handed to it.
pub struct Writer<S: Write> {
    sink: &mut S,
    buf: [u8; 128],
    n: usize,
    total: usize,
    ok: bool,
}

// Formats into sink. Ok(n): the n bytes of the text went to it; Err(n):
// the sink failed after n of them (at a piece's boundary or inside one).
#[format]
pub fn print<S: Write>(sink: &mut S, body: fn(&mut Writer<S>)) -> Result<usize, usize> {
    var w: Writer<S> = Writer { sink: sink, buf: [0; 128], n: 0, total: 0, ok: true }
    body(&mut w)
    flush(&mut w)
    if w.ok { Ok(w.total) } else { Err(w.total) }
}

fn flush<S: Write>(w: &mut Writer<S>) {
    if w.n == 0 { return }
    if w.ok {
        if w.sink.write(&w.buf[0..w.n]) {
            w.total += w.n
        } else {
            w.ok = false
        }
    }
    w.n = 0
}

// ---- the conversions: what a format call's pieces become ------------------------

// A piece of the format string, or a string argument: its bytes.
pub fn add_str<S: Write>(w: &mut Writer<S>, s: &[u8]) {
    for b in s {
        if w.n == CHUNK { flush(w) }
        w.buf[w.n] = b
        w.n += 1
    }
}

// The other conversions are fmt.write's, a piece at a time.
pub fn add_bool<S: Write>(w: &mut Writer<S>, v: bool) {
    add_str(w, if v { "true" } else { "false" })
}

pub fn add_u32<S: Write>(w: &mut Writer<S>, v: u32) {
    var t: [u8; 12] = [0; 12]
    var f = fmt.writer(&mut t)
    fmt.add_u32(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}

pub fn add_i32<S: Write>(w: &mut Writer<S>, v: i32) {
    var t: [u8; 12] = [0; 12]
    var f = fmt.writer(&mut t)
    fmt.add_i32(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}

pub fn add_u64<S: Write>(w: &mut Writer<S>, v: u64) {
    var t: [u8; 24] = [0; 24]
    var f = fmt.writer(&mut t)
    fmt.add_u64(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}

pub fn add_i64<S: Write>(w: &mut Writer<S>, v: i64) {
    var t: [u8; 24] = [0; 24]
    var f = fmt.writer(&mut t)
    fmt.add_i64(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}

pub fn add_q<S: Write>(w: &mut Writer<S>, raw: i32, frac: u8) {
    var t: [u8; 24] = [0; 24]
    var f = fmt.writer(&mut t)
    fmt.add_q(&mut f, raw, frac)
    add_str(w, &t[0..fmt.written(&f)])
}

pub fn add_f32<S: Write>(w: &mut Writer<S>, v: f32) {
    var t: [u8; 24] = [0; 24]
    var f = fmt.writer(&mut t)
    float.add_f32(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}

// fmt.float.add_f64's shim underneath (docs/fmt.md §11.3).
pub fn add_f64<S: Write>(w: &mut Writer<S>, v: f64) {
    var t: [u8; 32] = [0; 32]
    var f = fmt.writer(&mut t)
    float.add_f64(&mut f, v)
    add_str(w, &t[0..fmt.written(&f)])
}
