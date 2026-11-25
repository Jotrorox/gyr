// std.fmt.decode: deferred-log binary stream decoder (docs/fmt.md),
// matching src/fmt.c byte-for-byte for log records, timestamps, escapes,
// placeholders ({}, {:x}, {:X}, {:b}, {u8}, {u16}, {u32}, {i8}, {i16},
// {i32}, {x}, {b}, {s}), q<I,F> fixed-point values, stream resync, and
// COBS + CRC-8/SMBUS framing.
//
// Exports C-ABI entry points (`pub extern "C"`) so `mote build --lib`
// can build and link the decoder as a reusable library.

// Log severity levels (matching enum fmt_level in src/fmt.h).
pub const LEVEL_TRACE: u8 = 0
pub const LEVEL_DEBUG: u8 = 1
pub const LEVEL_INFO: u8 = 2
pub const LEVEL_WARN: u8 = 3
pub const LEVEL_ERROR: u8 = 4

// Wire argument kinds (matching enum fmt_kind in src/fmt.h).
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
pub const KIND_STR: u8 = 12

// Wire size in bytes for a fixed-size argument kind (matching fmt_kind_size).
pub fn kind_size(kind: u8) -> usize {
    match kind {
        0 => 1,
        1 => 2,
        2 => 4,
        3 => 8,
        4 => 1,
        5 => 2,
        6 => 4,
        7 => 8,
        8 => 1,
        9 => 1,
        10 => 2,
        11 => 4,
        _ => 0,
    }
}

struct Out {
    buf: &mut [u8],
    pos: usize,
}

struct ArgCur {
    off: usize,
}

fn put(w: &mut Out, b: u8) {
    if w.pos < w.buf.len() { w.buf[w.pos] = b }
    w.pos += 1
}

fn put_bytes(w: &mut Out, s: &[u8]) {
    for b in s { put(w, b) }
}

fn put_u64(w: &mut Out, v: u64) {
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

fn put_u64_padded(w: &mut Out, v: u64, width: usize) {
    var d: [u8; 20] = [0; 20]
    var n: usize = 0
    var x = v
    loop {
        d[n] = 48 + (x % 10) as u8
        n += 1
        x = x / 10
        if x == 0 { break }
    }
    var pad = if width > n { width - n } else { 0 }
    while pad > 0 {
        put(w, 48)
        pad -= 1
    }
    while n > 0 {
        n -= 1
        put(w, d[n])
    }
}

fn put_i64(w: &mut Out, v: i64) {
    if v < 0 {
        put(w, 45)
        put_u64(w, (0 -% v) as u64)
    } else {
        put_u64(w, v as u64)
    }
}

fn put_hex_u64(w: &mut Out, v: u64, upper: bool) {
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

fn put_bin_u64(w: &mut Out, v: u64) {
    var top: usize = 63
    while top > 0 && ((v >> top) & 1) == 0 {
        top -= 1
    }
    loop {
        put(w, 48 + ((v >> top) & 1) as u8)
        if top == 0 { break }
        top -= 1
    }
}

fn hexval(c: u8) -> u8 {
    if c >= 48 && c <= 57 {
        c - 48
    } else if c >= 97 && c <= 102 {
        c - 87
    } else if c >= 65 && c <= 70 {
        c - 55
    } else {
        0
    }
}

fn put_utf8_cp(w: &mut Out, cp: u32) {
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

// Formats timestamp `t_ns` as "SEC.UUUUUU" (matching fmt_time in src/fmt.c).
pub fn format_time(t_ns: u64, out: &mut [u8]) -> usize {
    var w = Out { buf: out, pos: 0 }
    let secs = t_ns / 1000000000
    let usecs = (t_ns / 1000) % 1000000
    put_u64(&mut w, secs)
    put(&mut w, 46)
    put_u64_padded(&mut w, usecs, 6)
    w.pos
}

// Formats a single wire value matching put_value in src/fmt.c.
fn put_value(
    w: &mut Out,
    kind: u8,
    frac: u8,
    args: &[u8],
    cur: &mut ArgCur,
    spec: u8,
) {
    if kind == KIND_STR {
        if cur.off + 2 > args.len() { return }
        let slen = (args[cur.off] as usize) | ((args[cur.off + 1] as usize) << 8)
        cur.off += 2
        let avail = if cur.off + slen <= args.len() { slen } else { args.len() - cur.off }
        var i: usize = 0
        while i < avail {
            put(w, args[cur.off + i])
            i += 1
        }
        cur.off += avail
        return
    }
    let sz = kind_size(kind)
    if sz == 0 || cur.off + sz > args.len() { return }
    var u: u64 = 0
    var i: usize = 0
    while i < sz {
        u = u | ((args[cur.off + i] as u64) << (8 * i))
        i += 1
    }
    cur.off += sz

    if kind == KIND_BOOL && spec == 100 {
        if u == 0 {
            put_bytes(w, "false")
        } else if u == 1 {
            put_bytes(w, "true")
        } else {
            put(w, 63)
            put_u64(w, u)
        }
        return
    }
    if spec == 120 {
        put_hex_u64(w, u, false)
        return
    }
    if spec == 88 {
        put_hex_u64(w, u, true)
        return
    }
    if spec == 98 {
        put_bin_u64(w, u)
        return
    }
    let is_signed = (kind >= KIND_I8 && kind <= KIND_I64) || kind >= KIND_Q8
    if is_signed && sz < 8 {
        let sign_bit = (u >> (8 * sz - 1)) & 1
        if sign_bit != 0 {
            u = u | (~0 << (8 * sz))
        }
    }
    if kind >= KIND_Q8 && kind <= KIND_Q32 {
        let v = u as i64
        let m: u64 = if v < 0 { (0 -% v) as u64 } else { v as u64 }
        let fbits = frac as u64
        let one: u64 = 1 << fbits
        let whole = m >> fbits
        var r = m & (one - 1)
        var p10: u64 = 1
        var fval: u64 = 0
        var d: usize = 0
        while p10 < one {
            p10 = p10 * 10
            r = r * 10
            fval = fval * 10 + (r >> fbits)
            r = r & (one - 1)
            d += 1
        }
        if 2 * r >= one {
            fval += 1
        }
        if v < 0 { put(w, 45) }
        put_u64(w, whole)
        if d > 0 {
            put(w, 46)
            put_u64_padded(w, fval, d)
        }
        return
    }
    if kind >= KIND_I8 && kind <= KIND_I64 {
        put_i64(w, u as i64)
    } else {
        put_u64(w, u)
    }
}

fn slice_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] { return false }
        i += 1
    }
    true
}

// Parses a placeholder starting at `fmt_str[p]` ('{').
// Returns (length_consumed, spec_byte, inline_kind_or_255).
fn parse_placeholder(fmt_str: &[u8], p: usize) -> (usize, u8, u8) {
    let n = fmt_str.len()
    if p + 1 >= n || fmt_str[p] != 123 { return (0, 0, 255) }
    if fmt_str[p + 1] == 125 {
        return (2, 100, 255)
    }
    if p + 3 < n && fmt_str[p + 1] == 58 && fmt_str[p + 3] == 125 {
        let sp = fmt_str[p + 2]
        if sp == 120 || sp == 88 || sp == 98 {
            return (4, sp, 255)
        }
    }
    var q = p + 1
    while q < n && fmt_str[q] != 125 && q - p <= 6 {
        q += 1
    }
    if q >= n || fmt_str[q] != 125 { return (0, 0, 255) }
    let tag = &fmt_str[p + 1..q]
    let len = q - p + 1
    if slice_eq(tag, "u8") { return (len, 100, KIND_U8) }
    if slice_eq(tag, "u16") { return (len, 100, KIND_U16) }
    if slice_eq(tag, "u32") { return (len, 100, KIND_U32) }
    if slice_eq(tag, "u64") { return (len, 100, KIND_U64) }
    if slice_eq(tag, "i8") { return (len, 100, KIND_I8) }
    if slice_eq(tag, "i16") { return (len, 100, KIND_I16) }
    if slice_eq(tag, "i32") { return (len, 100, KIND_I32) }
    if slice_eq(tag, "i64") { return (len, 100, KIND_I64) }
    if slice_eq(tag, "bool") { return (len, 100, KIND_BOOL) }
    if slice_eq(tag, "x") { return (len, 120, 254) }
    if slice_eq(tag, "X") { return (len, 88, 254) }
    if slice_eq(tag, "b") { return (len, 98, 254) }
    if slice_eq(tag, "s") { return (len, 100, KIND_STR) }
    (0, 0, 255)
}

// Decodes one deferred-log record body: renders `fmt_str` substituting
// placeholders from `args` according to `kinds`/`fracs` (or inline
// `{u8}`/`{i32}`/`{x}`/`{b}`/`{s}` tags). Returns bytes written (or needed).
pub fn decode_record(
    fmt_str: &[u8],
    kinds: &[u8],
    fracs: &[u8],
    args: &[u8],
    out: &mut [u8],
) -> usize {
    var w = Out { buf: out, pos: 0 }
    var cur = ArgCur { off: 0 }
    var p: usize = 0
    var k: usize = 0
    let n = fmt_str.len()

    while p < n {
        let ch = fmt_str[p]
        if ch == 92 {
            if p + 1 >= n {
                put(&mut w, 92)
                p += 1
            } else {
                let c = fmt_str[p + 1]
                if c == 110 {
                    put(&mut w, 10)
                    p += 2
                } else if c == 116 {
                    put(&mut w, 9)
                    p += 2
                } else if c == 114 {
                    put(&mut w, 13)
                    p += 2
                } else if c == 48 {
                    put(&mut w, 0)
                    p += 2
                } else if c == 120 && p + 4 <= n {
                    let b = (hexval(fmt_str[p + 2]) << 4) | hexval(fmt_str[p + 3])
                    put(&mut w, b)
                    p += 4
                } else if c == 117 && p + 3 < n && fmt_str[p + 2] == 123 {
                    var q = p + 3
                    var cp: u32 = 0
                    while q < n && fmt_str[q] != 125 {
                        cp = (cp << 4) | (hexval(fmt_str[q]) as u32)
                        q += 1
                    }
                    put_utf8_cp(&mut w, cp)
                    p = if q < n { q + 1 } else { n }
                } else {
                    put(&mut w, c)
                    p += 2
                }
            }
        } else if (ch == 123 || ch == 125) && p + 1 < n && fmt_str[p + 1] == ch {
            put(&mut w, ch)
            p += 2
        } else if ch == 123 {
            let (plen, spec, inline_kind) = parse_placeholder(fmt_str, p)
            if plen > 0 {
                let eff_kind: u8 = if inline_kind < 254 {
                    inline_kind
                } else if k < kinds.len() {
                    kinds[k]
                } else if inline_kind == 254 {
                    KIND_U32
                } else {
                    255
                }
                if eff_kind != 255 {
                    let eff_frac: u8 = if k < fracs.len() { fracs[k] } else { 0 }
                    put_value(&mut w, eff_kind, eff_frac, args, &mut cur, spec)
                    k += 1
                    p += plen
                    continue
                }
            }
            put(&mut w, ch)
            p += 1
        } else {
            put(&mut w, ch)
            p += 1
        }
    }
    w.pos
}

fn put_level_padded(w: &mut Out, level: u8) {
    match level {
        0 => put_bytes(w, "trace "),
        1 => put_bytes(w, "debug "),
        2 => put_bytes(w, "info  "),
        3 => put_bytes(w, "warn  "),
        4 => put_bytes(w, "error "),
        _ => put_bytes(w, "?     "),
    }
}

// Formats a complete deferred-log line matching emit() in src/fmt.c:
// `<prefix><SEC.UUUUUU> <level_5> <message>\n`
pub fn decode_line(
    prefix: &[u8],
    t_ns: u64,
    level: u8,
    fmt_str: &[u8],
    kinds: &[u8],
    fracs: &[u8],
    args: &[u8],
    out: &mut [u8],
) -> usize {
    var w = Out { buf: out, pos: 0 }
    put_bytes(&mut w, prefix)
    var ts_buf: [u8; 32] = [0; 32]
    let ts_len = format_time(t_ns, &mut ts_buf)
    let ts_n = if ts_len <= 32 { ts_len } else { 32 }
    put_bytes(&mut w, &ts_buf[0..ts_n])
    put(&mut w, 32)
    put_level_padded(&mut w, level)
    let rem = if w.pos < w.buf.len() { w.buf.len() - w.pos } else { 0 }
    if rem > 0 {
        let body_len = decode_record(fmt_str, kinds, fracs, args, &mut w.buf[w.pos..w.buf.len()])
        w.pos += body_len
    } else {
        var scratch: [u8; 1] = [0; 1]
        w.pos += decode_record(fmt_str, kinds, fracs, args, &mut scratch)
    }
    put(&mut w, 10)
    w.pos
}

// CRC-8/SMBUS (polynomial 0x07, initial 0), matching crc8() in src/fmt.c.
pub fn crc8(data: &[u8]) -> u8 {
    var c: u8 = 0
    for b in data {
        c = c ^ b
        var k: u8 = 0
        while k < 8 {
            c = if (c & 0x80) != 0 { (c << 1) ^ 0x07 } else { c << 1 }
            k += 1
        }
    }
    c
}

// Decodes one COBS-encoded frame (without trailing 0 delimiter) and
// verifies its trailing CRC-8/SMBUS byte, matching frame_end() in src/fmt.c.
// Returns Some(payload_len) excluding the CRC byte, or None on error.
pub fn decode_cobs_frame(frame: &[u8], out: &mut [u8]) -> Option<usize> {
    if frame.len() == 0 || frame.len() > 256 { return None }
    var dec: [u8; 256] = [0; 256]
    var i: usize = 0
    var n: usize = 0
    while i < frame.len() {
        let code = frame[i] as usize
        i += 1
        if code == 0 || i + code - 1 > frame.len() { return None }
        var k: usize = 1
        while k < code {
            if n >= 256 { return None }
            dec[n] = frame[i]
            n += 1
            i += 1
            k += 1
        }
        if code != 0xFF && i < frame.len() {
            if n >= 256 { return None }
            dec[n] = 0
            n += 1
        }
    }
    if n < 1 || crc8(&dec[0..n]) != 0 { return None }
    let payload_len = n - 1
    var j: usize = 0
    while j < payload_len && j < out.len() {
        out[j] = dec[j]
        j += 1
    }
    Some(payload_len)
}

// Checks whether a buffered record payload matches its declared bool fields
// (0 or 1), matching plausible() in src/fmt.c for stream resynchronization.
pub fn is_plausible(kinds: &[u8], args: &[u8]) -> bool {
    var off: usize = 0
    for kind in kinds {
        let sz = kind_size(kind)
        if off + sz > args.len() { return false }
        if kind == KIND_BOOL && args[off] > 1 { return false }
        off += sz
    }
    true
}

// ---- C-ABI library exports (`mote build --lib`) -----------------------------

pub extern "C" fn mote_fmt_format_time(t_ns: u64, out: &mut [u8]) -> usize {
    format_time(t_ns, out)
}

pub extern "C" fn mote_fmt_crc8(data: &[u8]) -> u8 {
    crc8(data)
}

pub extern "C" fn mote_fmt_decode_record(
    fmt_str: &[u8],
    kinds: &[u8],
    fracs: &[u8],
    args: &[u8],
    out: &mut [u8],
) -> usize {
    decode_record(fmt_str, kinds, fracs, args, out)
}

pub extern "C" fn mote_fmt_decode_line(
    t_ns: u64,
    level: u8,
    fmt_str: &[u8],
    kinds: &[u8],
    fracs: &[u8],
    args: &[u8],
    out: &mut [u8],
) -> usize {
    decode_line("", t_ns, level, fmt_str, kinds, fracs, args, out)
}

pub extern "C" fn mote_fmt_decode_frame(frame: &[u8], out: &mut [u8]) -> usize {
    match decode_cobs_frame(frame, out) {
        Some(n) => n,
        None => (0 as usize) -% 1,
    }
}
