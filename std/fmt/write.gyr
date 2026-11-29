// The buffer formatter (doc.pdf: "formatter into a buffer (1)", "respond_fmt
// uses the Tier 1 buffer formatter, about 1 KB of flash"; docs/fmt.md §9):
// text made on the part, into a buffer the caller owns.
//
//     var line: [u8; 32] = [0; 32]
//     match fmt.write(&mut line, "seq {} at {} C", seq, temp) {
//         Ok(n) => send(&line[0..n]),
//         Err(full) => ...,            // full.needed bytes would have held it
//     }
//
// A call of a #[format] function gives a format string and its arguments
// where the function declares its last parameter; the compiler checks the
// string against the arguments and makes the block that parameter is: one
// add_* call per piece, on a Writer. So nothing reads a format string at
// run time, and a program pays for the conversions it uses. It is Tier 1:
// a program that formats is refused on a part without datastacks.

// Where a format call writes: the buffer, and how many bytes the text has
// so far. Bytes past the buffer's end are counted and dropped, never
// written: a full buffer is a result, not a trap.
pub struct Writer {
    buf: &mut [u8],
    n: usize,
}

// The text did not fit: the buffer holds its first bytes, and `needed` is
// the length of all of it.
pub struct Full { pub needed: usize }

// Formats into buf from its first byte. Ok(n): the text is buf[0..n].
#[format]
pub fn write(buf: &mut [u8], body: fn(&mut Writer)) -> Result<usize, Full> {
    var w = Writer { buf: buf, n: 0 }
    body(&mut w)
    if w.n > w.buf.len() { Err(Full { needed: w.n }) } else { Ok(w.n) }
}

// A text of at most n bytes, by value: what a #[format] function that
// cannot take a block (an async fn) declares as its last parameter.
pub struct Text<n: usize> {
    bytes: [u8; n],
    len: usize,
    pub full: bool,    // the text was longer than n bytes and is cut short
}

// fmt.text(n = 64, "seq {}", seq): the formatted text, cut at n bytes.
#[format]
pub fn text<n: usize>(body: fn(&mut Writer)) -> Text<n> {
    var t: Text<n> = Text { bytes: [0; n], len: 0, full: false }
    var w = Writer { buf: &mut t.bytes, n: 0 }
    body(&mut w)
    t.full = w.n > n
    t.len = if t.full { n } else { w.n }
    t
}

// The text's bytes.
pub fn bytes<n: usize>(t: &Text<n>) -> &[u8] { &t.bytes[0..t.len] }

// A Writer over buf, for a conversion called by hand (fmt.sink's writers
// make each piece's text so, docs/fmt.md §11.5), and the length of what it
// wrote (past buf's end: counted, not written).
pub fn writer(buf: &mut [u8]) -> Writer { Writer { buf: buf, n: 0 } }

pub fn written(w: &Writer) -> usize { w.n }

// ---- the conversions: what a format call's pieces become ------------------------

fn put(w: &mut Writer, b: u8) {
    if w.n < w.buf.len() { w.buf[w.n] = b }
    w.n += 1
}

// A piece of the format string, a Str or a byte slice: its bytes.
pub fn add_str(w: &mut Writer, s: &[u8]) {
    for b in s { put(w, b) }
}

// true or false.
pub fn add_bool(w: &mut Writer, v: bool) {
    add_str(w, if v { "true" } else { "false" })
}

// Decimal, without leading zeros: u8, u16, u32 and a 32-bit usize.
pub fn add_u32(w: &mut Writer, v: u32) {
    var digits: [u8; 10] = [0; 10]
    var n: usize = 0
    var x = v
    loop {
        digits[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        put(w, digits[n])
    }
}

// Decimal with a '-' when negative: i8, i16, i32.
pub fn add_i32(w: &mut Writer, v: i32) {
    var m = v as u32
    if v < 0 {
        put(w, 45)
        m = 0 -% m
    }
    add_u32(w, m)
}

pub fn add_u64(w: &mut Writer, v: u64) {
    var digits: [u8; 20] = [0; 20]
    var n: usize = 0
    var x = v
    loop {
        digits[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        put(w, digits[n])
    }
}

pub fn add_i64(w: &mut Writer, v: i64) {
    var m = v as u64
    if v < 0 {
        put(w, 45)
        m = 0 -% m
    }
    add_u64(w, m)
}

// A q<I,F> from its raw bits, sign-extended: raw / 2^frac, rounded half up
// to the fewest decimals d with 10^d >= 2^frac, which tell any two steps
// apart (q<8,8>: three, 21.500), as the log's decoder prints one.
pub fn add_q(w: &mut Writer, raw: i32, frac: u8) {
    var m = raw as u32
    if raw < 0 {
        put(w, 45)
        m = 0 -% m
    }
    add_u32(w, m >> frac)
    if frac == 0 { return }
    // d = ceil(frac x log10(2)); 1233 / 4096 is log10(2) to five places,
    // exact for every frac up to 31.
    let d = ((frac as usize) * 1233 + 4095) >> 12
    let mask: u32 = (1 << frac) -% 1
    var r = m & mask
    var digits: [u8; 10] = [0; 10]
    var i: usize = 0
    while i < d {   // a digit at a time: r < 2^31, so r x 10 fits 64 bits
        let t = (r as u64) *% 10
        digits[i] = (t >> frac) as u8
        r = (t as u32) & mask
        i += 1
    }
    // half up; the carry never leaves the fraction: the largest one,
    // 1 - 2^-frac, is at most 1 - 10^-d, more than half a step from 1
    if (r >> (frac - 1)) != 0 {
        var k = d
        while k > 0 {
            k -= 1
            if digits[k] < 9 {
                digits[k] += 1
                break
            }
            digits[k] = 0
        }
    }
    put(w, 46)
    i = 0
    while i < d {
        put(w, 48 + digits[i])
        i += 1
    }
}
