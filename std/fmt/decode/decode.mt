// std.fmt.decode: the deferred log's decoder (docs/fmt.md §6, §10), in
// Mote. It is src/fmt.c's decoder line for line: the same records, the
// same resynchronisation, the same frames, the same text, byte for byte.
// mote links it into its own binary (build.sh's bootstrap, docs/fmt.md
// §10.3): `mote sim` and `mote flash --monitor` print what this module
// writes. A program can use it too: `use fmt.decode`.
//
// The state is a c struct the caller holds (C embeds it in its struct
// fmt_decoder); the log table comes as bytes (§10.2's layout), the text
// goes into the caller's buffer, a call at a time:
//
//     var d: decode.Decoder = decode.new()
//     decode.start(&mut d, "", false)
//     var n = decode.feed(&mut d, &table, b, t_ns, &mut out)    // out[0..n]
//     while d.more != 0 { n = decode.pump(&mut d, &table, &mut out) }
//     n = decode.finish(&mut d, &table, t_ns, &mut out)

// docs/fmt.md §7's limits, as src/fmt.h has them.
pub const MAX_ARGS: usize = 16
pub const RECORD_MAX: usize = 130        // 2 + 8 x MAX_ARGS: the longest record
pub const FRAME_MAX: usize = 256         // a frame's bytes before its zero (FMT_FRAME_MAX)
pub const PREFIX_MAX: usize = 32         // bytes of the prefix before each line

// The argument kinds of a record (src/fmt.h's enum fmt_kind) and their
// sizes in wire layout.
pub const KIND_U8: u8 = 0
pub const KIND_U16: u8 = 1
pub const KIND_U32: u8 = 2
pub const KIND_U64: u8 = 3
pub const KIND_I8: u8 = 4
pub const KIND_I16: u8 = 5
pub const KIND_I32: u8 = 6
pub const KIND_I64: u8 = 7
pub const KIND_BOOL: u8 = 8
pub const KIND_Q8: u8 = 9
pub const KIND_Q16: u8 = 10
pub const KIND_Q32: u8 = 11

pub fn kind_size(kind: u8) -> usize {
    match kind {
        0 | 4 | 8 | 9 => 1,
        1 | 5 | 10 => 2,
        2 | 6 | 11 => 4,
        3 | 7 => 8,
        _ => 0,
    }
}

// The decoder's state (src/fmt.h's struct fmt_decoder, less what C keeps:
// the table, the stream, the prefix's pointer).
pub struct Decoder c {
    buf: [u8; 130],          // the record being read
    times: [u64; 130],       // when each byte of buf came
    n: u32,                  // bytes of it so far
    need: u32,               // its length once its ID is known (0: not yet)
    site: u32,               // its ID, 0: none yet
    skipped: u64,            // bytes dropped since the last record
    skip_time: u64,
    pub records: u64,        // totals
    pub dropped: u64,
    frame: [u8; 257],        // a frame's bytes (the first FRAME_MAX + 1 kept)
    fn_: u32,                // bytes of the frame so far
    ftime: u64,              // when its first byte came
    prefix: [u8; 32],
    prefix_len: u32,
    frames: u8,              // the stream is frames (docs/fmt.md §6.1)
    pub more: u8,            // feed or pump stopped for room: call pump
}

pub fn new() -> Decoder {
    Decoder {
        buf: [0; 130],
        times: [0; 130],
        n: 0,
        need: 0,
        site: 0,
        skipped: 0,
        skip_time: 0,
        records: 0,
        dropped: 0,
        frame: [0; 257],
        fn_: 0,
        ftime: 0,
        prefix: [0; 32],
        prefix_len: 0,
        frames: 0,
        more: 0,
    }
}

// ---- the table (docs/fmt.md §10.2) -------------------------------------------------
//
// u32 N, N u32 offsets (from the table's start), then per site: u8 level,
// u8 nargs, nargs kinds, nargs fraction bits, u16 the format's length, the
// format as written. Little-endian.

fn rd16(t: &[u8], at: usize) -> usize { (t[at] as usize) | ((t[at + 1] as usize) << 8) }

fn rd32(t: &[u8], at: usize) -> usize {
    rd16(t, at) | (rd16(t, at + 2) << 16)
}

fn sites(t: &[u8]) -> usize { if t.len() < 4 { 0 } else { rd32(t, 0) } }

// Where site id's record starts.
fn site_at(t: &[u8], id: u32) -> usize { rd32(t, 4 * (id as usize)) }

fn site_level(t: &[u8], id: u32) -> u8 { t[site_at(t, id)] }

fn site_nargs(t: &[u8], id: u32) -> usize { t[site_at(t, id) + 1] as usize }

fn site_kind(t: &[u8], id: u32, k: usize) -> u8 { t[site_at(t, id) + 2 + k] }

fn site_frac(t: &[u8], id: u32, k: usize) -> u8 {
    t[site_at(t, id) + 2 + site_nargs(t, id) + k]
}

fn site_text(t: &[u8], id: u32) -> &[u8] {
    let at = site_at(t, id) + 2 + 2 * site_nargs(t, id)
    &t[at + 2..at + 2 + rd16(t, at)]
}

// ---- text into the caller's buffer -------------------------------------------------

struct Out {
    buf: &mut [u8],
    pos: usize,
}

// Bytes past the buffer are dropped: the caller's buffer is sized so that
// none is (feed stops for room before a line, §10.2).
fn put(w: &mut Out, b: u8) {
    if w.pos < w.buf.len() {
        w.buf[w.pos] = b
        w.pos += 1
    }
}

fn puts(w: &mut Out, s: &[u8]) {
    for b in s { put(w, b) }
}

fn put_dec(w: &mut Out, v: u64) {
    var d: [u8; 20] = [0; 20]
    var n: usize = 0
    var x = v
    loop {
        d[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        put(w, d[n])
    }
}

// v in decimal with zeros in front to `width` digits (printf's %0*llu).
fn put_dec_width(w: &mut Out, v: u64, width: usize) {
    var digits: usize = 1
    var x = v / 10
    while x != 0 {
        digits += 1
        x = x / 10
    }
    while digits < width {
        put(w, 48)
        digits += 1
    }
    put_dec(w, v)
}

fn put_hex(w: &mut Out, v: u64, upper: bool) {
    var d: [u8; 16] = [0; 16]
    var n: usize = 0
    var x = v
    loop {
        let nib = (x & 15) as u8
        d[n] = if nib < 10 { 48 + nib } else if upper { 55 + nib } else { 87 + nib }
        n += 1
        x = x >> 4
        if x == 0 { break }
    }
    while n > 0 {
        n -= 1
        put(w, d[n])
    }
}

fn put_hex2(w: &mut Out, b: u8) {
    let hi = b >> 4
    let lo = b & 15
    put(w, if hi < 10 { 48 + hi } else { 87 + hi })
    put(w, if lo < 10 { 48 + lo } else { 87 + lo })
}

fn put_prefix(w: &mut Out, d: &Decoder) {
    var i: usize = 0
    while i < (d.prefix_len as usize) {
        put(w, d.prefix[i])
        i += 1
    }
}

// "12.345678": seconds, to the microsecond, rounded down (fmt_time).
fn put_time(w: &mut Out, t_ns: u64) {
    put_dec(w, t_ns / 1000000000)
    put(w, 46)
    put_dec_width(w, t_ns / 1000 % 1000000, 6)
}

fn plural(w: &mut Out, n: u64) {
    if n != 1 { put(w, 115) }
}

// ---- a record's text ---------------------------------------------------------------

fn hexval(c: u8) -> u32 {
    if c >= 48 && c <= 57 {
        (c - 48) as u32
    } else if c >= 97 && c <= 102 {
        (c - 87) as u32
    } else if c >= 65 && c <= 70 {
        (c - 55) as u32
    } else {
        0
    }
}

// The escape at s[p] (a backslash) as the lexer accepted it: its length.
fn escape_len(s: &[u8], p: usize) -> usize {
    let e = s.len()
    if p + 1 >= e { return 1 }
    if s[p + 1] == 120 { return if p + 4 <= e { 4 } else { e - p } }
    if s[p + 1] == 117 {
        var q = p + 2
        while q < e && s[q] != 125 { q += 1 }
        return if q < e { q + 1 - p } else { e - p }
    }
    2
}

// The placeholder at s[p] ('{', not "{{"): its length and spec ('d', 'x',
// 'X', 'b'), or length 0 when it is none.
fn hole(s: &[u8], p: usize) -> (usize, u8) {
    let e = s.len()
    if p + 1 < e && s[p + 1] == 125 { return (2, 100) }
    if p + 3 < e && s[p + 1] == 58 && (s[p + 2] == 120 || s[p + 2] == 88 || s[p + 2] == 98) &&
        s[p + 3] == 125 {
        return (4, s[p + 2])
    }
    (0, 0)
}

// The code point of the hex digits s[a..b] as UTF-8, each byte as C's
// fputc of an int keeps it (its low eight bits).
fn put_utf8(w: &mut Out, s: &[u8], a: usize, b: usize) {
    var cp: u32 = 0
    var i = a
    while i < b {
        cp = cp *% 16 +% hexval(s[i])
        i += 1
    }
    if cp < 0x80 {
        put(w, cp as u8)
    } else if cp < 0x800 {
        put(w, (0xC0 | (cp >> 6)) as u8)
        put(w, (0x80 | (cp & 0x3F)) as u8)
    } else if cp < 0x10000 {
        put(w, (0xE0 | (cp >> 12)) as u8)
        put(w, (0x80 | ((cp >> 6) & 0x3F)) as u8)
        put(w, (0x80 | (cp & 0x3F)) as u8)
    } else {
        put(w, (0xF0 | (cp >> 18)) as u8)
        put(w, (0x80 | ((cp >> 12) & 0x3F)) as u8)
        put(w, (0x80 | ((cp >> 6) & 0x3F)) as u8)
        put(w, (0x80 | (cp & 0x3F)) as u8)
    }
}

// One argument, as its placeholder asks (put_value); frac: a q's F.
fn put_value(w: &mut Out, kind: u8, frac: u8, b: &[u8], at: usize, spec: u8) {
    let size = kind_size(kind)
    var u: u64 = 0
    var i: usize = 0
    while i < size {
        u = u | ((b[at + i] as u64) << (8 * i))
        i += 1
    }
    if kind == KIND_BOOL && spec == 100 {
        if u <= 1 {
            puts(w, if u == 1 { "true" } else { "false" })
        } else {
            put(w, 63)
            put_dec(w, u)
        }
        return
    }
    if spec == 120 || spec == 88 {
        put_hex(w, u, spec == 88)
        return
    }
    if spec == 98 {
        var top: u64 = 63
        while top > 0 && ((u >> top) & 1) == 0 { top -= 1 }
        loop {
            put(w, 48 + ((u >> top) & 1) as u8)
            if top == 0 { break }
            top -= 1
        }
        return
    }
    let sgn = (kind >= KIND_I8 && kind <= KIND_I64) || kind >= KIND_Q8
    if sgn && size < 8 && ((u >> (8 * size - 1)) & 1) != 0 {
        u = u | (0xFFFF_FFFF_FFFF_FFFF << (8 * size))
    }
    let neg = sgn && (u >> 63) != 0
    let m = if neg { 0 -% u } else { u }
    if kind >= KIND_Q8 {
        // raw / 2^F, to the fewest decimals d with 10^d >= 2^F (q<8,8>: 3)
        let f = frac as u64
        let one: u64 = 1 << f
        let whole = m >> f
        var r = m & (one - 1)
        var p10: u64 = 1
        var fv: u64 = 0
        var d: usize = 0
        while p10 < one {
            p10 = p10 * 10
            r = r * 10
            fv = fv * 10 + (r >> f)
            r = r & (one - 1)
            d += 1
        }
        if 2 * r >= one { fv += 1 }
        if neg { put(w, 45) }
        put_dec(w, whole)
        if d > 0 {
            put(w, 46)
            put_dec_width(w, fv, d)
        }
        return
    }
    if neg { put(w, 45) }
    put_dec(w, m)
}

// The format string with its escapes decoded and its placeholders filled.
fn render(w: &mut Out, t: &[u8], id: u32, args: &[u8]) {
    let s = site_text(t, id)
    let nargs = site_nargs(t, id)
    let e = s.len()
    var p: usize = 0
    var k: usize = 0
    var off: usize = 2
    while p < e {
        let c0 = s[p]
        if c0 == 92 {
            let n = escape_len(s, p)
            let c = if n > 1 { s[p + 1] } else { 92 }
            if c == 110 {
                put(w, 10)
            } else if c == 116 {
                put(w, 9)
            } else if c == 114 {
                put(w, 13)
            } else if c == 48 {
                put(w, 0)
            } else if c == 120 && n == 4 {
                put(w, (hexval(s[p + 2]) * 16 + hexval(s[p + 3])) as u8)
            } else if c == 117 {
                put_utf8(w, s, p + 3, p + n - 1)
            } else {
                put(w, c)
            }
            p += n
            continue
        }
        if (c0 == 123 || c0 == 125) && p + 1 < e && s[p + 1] == c0 {
            put(w, c0)
            p += 2
            continue
        }
        if c0 == 123 && k < nargs {
            let (n, spec) = hole(s, p)
            if n > 0 {
                let kind = site_kind(t, id, k)
                put_value(w, kind, site_frac(t, id, k), args, off, spec)
                off += kind_size(kind)
                k += 1
                p += n
                continue
            }
        }
        put(w, c0)
        p += 1
    }
}

// ---- records -----------------------------------------------------------------------

// The level, padded to five (%-5s).
fn put_level(w: &mut Out, l: u8) {
    match l {
        0 => puts(w, "trace"),
        1 => puts(w, "debug"),
        2 => puts(w, "info "),
        3 => puts(w, "warn "),
        _ => puts(w, "error"),
    }
}

fn flush_skipped(d: &mut Decoder, w: &mut Out) {
    if d.skipped == 0 { return }
    put_prefix(w, d)
    put_time(w, d.skip_time)
    puts(w, " ?     skipped ")
    put_dec(w, d.skipped)
    puts(w, " byte")
    plural(w, d.skipped)
    puts(w, " that start")
    if d.skipped == 1 { put(w, 115) }
    puts(w, " no record\n")
    d.dropped += d.skipped
    d.skipped = 0
}

// Drops the first k bytes of the record buffer.
fn shift(d: &mut Decoder, k: u32) {
    d.n -= k
    var i: usize = 0
    while i < (d.n as usize) {
        d.buf[i] = d.buf[i + (k as usize)]
        d.times[i] = d.times[i + (k as usize)]
        i += 1
    }
}

// Prints the record in the first d.need bytes and keeps the bytes after it.
fn emit(d: &mut Decoder, t: &[u8], w: &mut Out) {
    flush_skipped(d, w)
    put_prefix(w, d)
    put_time(w, d.times[0])
    put(w, 32)
    put_level(w, site_level(t, d.site))
    put(w, 32)
    render(w, t, d.site, &d.buf)
    put(w, 10)
    d.records += 1
    shift(d, d.need)
    d.need = 0
    d.site = 0
}

// Does the record in buf hold a value its types allow (a bool is 0 or 1)?
fn plausible(d: &Decoder, t: &[u8]) -> bool {
    var off: usize = 2
    var k: usize = 0
    while k < site_nargs(t, d.site) {
        let kind = site_kind(t, d.site, k)
        if kind == KIND_BOOL && d.buf[off] > 1 { return false }
        off += kind_size(kind)
        k += 1
    }
    true
}

// The room a record's line may need: the prefix, the time and level, a
// skipped line before it, the format as written and 64 bytes a value.
fn room(d: &Decoder, t: &[u8]) -> usize {
    (d.prefix_len as usize) * 2 + 160 + site_text(t, d.site).len() + 64 * site_nargs(t, d.site)
}

// The resynchronising loop of fmt_decoder_feed, until it needs a byte or
// the buffer has no room for the next line.
fn run(d: &mut Decoder, t: &[u8], w: &mut Out) {
    d.more = 0
    loop {
        if d.n >= 2 && d.site == 0 {
            let id = (d.buf[0] as u32) | ((d.buf[1] as u32) << 8)
            if id >= 1 && (id as usize) <= sites(t) {
                d.site = id
                d.need = 2
                var k: usize = 0
                while k < site_nargs(t, id) {
                    d.need += kind_size(site_kind(t, id, k)) as u32
                    k += 1
                }
            }
        }
        if d.n >= 2 && (d.site == 0 || (d.n >= d.need && !plausible(d, t))) {
            // no record starts at the first byte: drop it, and look again
            // from the next one with the bytes already read
            if d.skipped == 0 { d.skip_time = d.times[0] }
            d.skipped += 1
            shift(d, 1)
            d.site = 0
            d.need = 0
            continue
        }
        if d.site != 0 && d.n >= d.need {
            if w.pos > 0 && w.buf.len() - w.pos < room(d, t) {
                d.more = 1
                return
            }
            emit(d, t, w)
            continue
        }
        return
    }
}

// ---- frames (docs/fmt.md §6.1) -------------------------------------------------------

// CRC-8/SMBUS: polynomial 0x07, initial 0.
pub fn crc8(b: &[u8]) -> u8 {
    var c: u8 = 0
    for x in b {
        c = c ^ x
        var k: u8 = 0
        while k < 8 {
            c = if (c & 0x80) != 0 { (c << 1) ^ 0x07 } else { c << 1 }
            k += 1
        }
    }
    c
}

fn frame_drop(d: &mut Decoder, w: &mut Out, why: &[u8]) {
    put_prefix(w, d)
    put_time(w, d.ftime)
    puts(w, " ?     frame dropped (")
    put_dec(w, d.fn_ as u64)
    puts(w, " byte")
    plural(w, d.fn_ as u64)
    puts(w, "): ")
    puts(w, why)
    put(w, 10)
    d.dropped += (d.fn_ as u64) + 1   // and its zero
}

// The frame in d.frame[0..fn_) has ended at a zero.
fn frame_end(d: &mut Decoder, w: &mut Out) {
    let len = d.fn_ as usize
    if len > FRAME_MAX {
        frame_drop(d, w, "longer than FMT_FRAME_MAX (256) bytes")
        return
    }
    if len == 0 {
        frame_drop(d, w, "a lone zero")
        return
    }
    var dec: [u8; 256] = [0; 256]
    var i: usize = 0
    var n: usize = 0
    while i < len {
        let code = d.frame[i] as usize
        i += 1
        if i + code - 1 > len {
            frame_drop(d, w, "a COBS run cut short")
            return
        }
        var k: usize = 1
        while k < code {
            dec[n] = d.frame[i]
            n += 1
            i += 1
            k += 1
        }
        if code != 0xFF && i < len {
            dec[n] = 0
            n += 1
        }
    }
    if n < 1 {
        frame_drop(d, w, "no CRC byte")
        return
    }
    if crc8(&dec[0..n]) != 0 {
        frame_drop(d, w, "its CRC-8 does not check")
        return
    }
    put_prefix(w, d)
    put_time(w, d.ftime)
    puts(w, " frame ")
    put_dec(w, (n - 1) as u64)
    puts(w, " byte")
    plural(w, (n - 1) as u64)
    put(w, 58)
    var k: usize = 0
    while k + 1 < n {
        put(w, 32)
        put_hex2(w, dec[k])
        k += 1
    }
    put(w, 10)
    d.records += 1
}

fn frame_feed(d: &mut Decoder, w: &mut Out, b: u8, t_ns: u64) {
    if d.fn_ == 0 { d.ftime = t_ns }
    if b == 0 {
        frame_end(d, w)
        d.fn_ = 0
        return
    }
    if (d.fn_ as usize) < FRAME_MAX + 1 { d.frame[d.fn_ as usize] = b }
    if d.fn_ < 0xFFFF_FFFF { d.fn_ += 1 }
}

// ---- the calls -----------------------------------------------------------------------

// A fresh stream: prefix before each line, frames or records.
pub fn start(d: &mut Decoder, prefix: &[u8], frames: bool) {
    d.n = 0
    d.need = 0
    d.site = 0
    d.skipped = 0
    d.skip_time = 0
    d.fn_ = 0
    d.ftime = 0
    d.more = 0
    d.frames = if frames { 1 } else { 0 }
    var i: usize = 0
    while i < prefix.len() && i < PREFIX_MAX {
        d.prefix[i] = prefix[i]
        i += 1
    }
    d.prefix_len = i as u32
}

// Byte b of the stream, which came at t_ns: the lines it completes into
// out, their length the result. d.more: call pump for the rest.
pub fn feed(d: &mut Decoder, t: &[u8], b: u8, t_ns: u64, out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    if d.frames != 0 {
        frame_feed(d, &mut w, b, t_ns)
        return w.pos
    }
    d.times[d.n as usize] = t_ns
    d.buf[d.n as usize] = b
    d.n += 1
    run(d, t, &mut w)
    w.pos
}

// The lines feed had no room for.
pub fn pump(d: &mut Decoder, t: &[u8], out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    run(d, t, &mut w)
    w.pos
}

// The end of the stream at t_ns: a record or a frame cut short is reported.
pub fn finish(d: &mut Decoder, t: &[u8], t_ns: u64, out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    if d.frames != 0 {
        if d.fn_ != 0 {
            put_prefix(&mut w, d)
            put_time(&mut w, d.ftime)
            puts(&mut w, " ?     the stream ends inside a frame (")
            put_dec(&mut w, d.fn_ as u64)
            puts(&mut w, " byte")
            plural(&mut w, d.fn_ as u64)
            puts(&mut w, ")\n")
            d.dropped += d.fn_ as u64
            d.fn_ = 0
        }
        return w.pos
    }
    flush_skipped(d, &mut w)
    if d.n != 0 && d.site == 0 {
        put_prefix(&mut w, d)
        put_time(&mut w, d.times[0])
        puts(&mut w, " ?     the stream ends inside a record's ID (1 byte)\n")
        d.dropped += d.n as u64
        d.n = 0
    }
    if d.site != 0 {
        put_prefix(&mut w, d)
        put_time(&mut w, t_ns)
        puts(&mut w, " ?     record ")
        put_dec(&mut w, d.site as u64)
        puts(&mut w, " cut short: ")
        put_dec(&mut w, d.n as u64)
        puts(&mut w, " of its ")
        put_dec(&mut w, d.need as u64)
        puts(&mut w, " bytes came\n")
        d.dropped += d.n as u64
        d.n = 0
        d.need = 0
        d.site = 0
    }
    w.pos
}

// ---- what C calls (docs/fmt.md §10.3) -----------------------------------------------

pub extern "C" fn mote_fmt_start(d: &mut Decoder, prefix: &[u8], frames: bool) {
    start(d, prefix, frames)
}

pub extern "C" fn mote_fmt_feed(d: &mut Decoder, table: &[u8], b: u8, t_ns: u64, out: &mut [u8]) -> usize {
    feed(d, table, b, t_ns, out)
}

pub extern "C" fn mote_fmt_pump(d: &mut Decoder, table: &[u8], out: &mut [u8]) -> usize {
    pump(d, table, out)
}

pub extern "C" fn mote_fmt_finish(d: &mut Decoder, table: &[u8], t_ns: u64, out: &mut [u8]) -> usize {
    finish(d, table, t_ns, out)
}
