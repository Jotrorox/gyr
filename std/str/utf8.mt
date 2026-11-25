// std.str (UTF-8, comparison, search, split, trim, ASCII and builders):
// extends std/str/str.mt without changing any existing signature. Every
// query operates on byte slices (&[u8], in RAM or flash); the builders
// push onto a caller-owned growing byte array ([u8; >..]).

// Lexicographic comparison result for byte slices.
pub enum Ordering {
    Less,
    Equal,
    Greater,
}

// ---- UTF-8 (RFC 3629) -------------------------------------------------------

// Expected UTF-8 byte length (1..=4) for lead byte `lead`, or 0 when
// `lead` cannot start a valid UTF-8 sequence (continuation 0x80..0xBF,
// overlong lead 0xC0..0xC1, or out-of-range 0xF5..0xFF).
pub fn utf8_char_len(lead: u8) -> usize {
    if lead < 0x80 {
        1
    } else if lead >= 0xC2 && lead <= 0xDF {
        2
    } else if lead >= 0xE0 && lead <= 0xEF {
        3
    } else if lead >= 0xF0 && lead <= 0xF4 {
        4
    } else {
        0
    }
}

fn is_cont(b: u8) -> bool { (b & 0xC0) == 0x80 }

// Decodes the first UTF-8 scalar value from `s`, returning
// Some((codepoint, byte_len)) or None if `s` is empty or starts with an
// invalid, truncated, overlong, surrogate (U+D800..U+DFFF), or out-of-range
// (> U+10FFFF) byte sequence.
pub fn decode_char(s: &[u8]) -> Option<(u32, usize)> {
    if s.len() == 0 { return None }
    let b0 = s[0]
    if b0 < 0x80 {
        return Some((b0 as u32, 1))
    }
    if b0 >= 0xC2 && b0 <= 0xDF {
        if s.len() < 2 { return None }
        let b1 = s[1]
        if !is_cont(b1) { return None }
        let cp = (((b0 & 0x1F) as u32) << 6) | ((b1 & 0x3F) as u32)
        return Some((cp, 2))
    }
    if b0 >= 0xE0 && b0 <= 0xEF {
        if s.len() < 3 { return None }
        let b1 = s[1]
        let b2 = s[2]
        if !is_cont(b1) || !is_cont(b2) { return None }
        // Reject overlong 3-byte sequences (E0 80..9F ..)
        if b0 == 0xE0 && b1 < 0xA0 { return None }
        // Reject UTF-16 surrogates U+D800..U+DFFF (ED A0..BF ..)
        if b0 == 0xED && b1 >= 0xA0 { return None }
        let cp = (((b0 & 0x0F) as u32) << 12) | (((b1 & 0x3F) as u32) << 6) | ((b2 & 0x3F) as u32)
        return Some((cp, 3))
    }
    if b0 >= 0xF0 && b0 <= 0xF4 {
        if s.len() < 4 { return None }
        let b1 = s[1]
        let b2 = s[2]
        let b3 = s[3]
        if !is_cont(b1) || !is_cont(b2) || !is_cont(b3) { return None }
        // Reject overlong 4-byte sequences (F0 80..8F ..)
        if b0 == 0xF0 && b1 < 0x90 { return None }
        // Reject code points above U+10FFFF (F4 90..BF ..)
        if b0 == 0xF4 && b1 >= 0x90 { return None }
        let cp = (((b0 & 0x07) as u32) << 18) | (((b1 & 0x3F) as u32) << 12) | (((b2 & 0x3F) as u32) << 6) | ((b3 & 0x3F) as u32)
        return Some((cp, 4))
    }
    None
}

// Whether all bytes of `s` form valid RFC 3629 UTF-8.
pub fn is_valid_utf8(s: &[u8]) -> bool {
    var i: usize = 0
    while i < s.len() {
        match decode_char(&s[i..s.len()]) {
            Some((_, n)) => { i += n }
            None => return false,
        }
    }
    true
}

// Encodes Unicode scalar value `cp` into `out` as UTF-8, returning
// Some(bytes_written). Returns None if `cp` is a surrogate
// (0xD800..=0xDFFF), exceeds 0x10FFFF, or does not fit in `out`.
pub fn encode_char(cp: u32, out: &mut [u8]) -> Option<usize> {
    if cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) {
        return None
    }
    if cp < 0x80 {
        if out.len() < 1 { return None }
        out[0] = cp as u8
        return Some(1)
    }
    if cp < 0x800 {
        if out.len() < 2 { return None }
        out[0] = (0xC0 | (cp >> 6)) as u8
        out[1] = (0x80 | (cp & 0x3F)) as u8
        return Some(2)
    }
    if cp < 0x10000 {
        if out.len() < 3 { return None }
        out[0] = (0xE0 | (cp >> 12)) as u8
        out[1] = (0x80 | ((cp >> 6) & 0x3F)) as u8
        out[2] = (0x80 | (cp & 0x3F)) as u8
        return Some(3)
    }
    if out.len() < 4 { return None }
    out[0] = (0xF0 | (cp >> 18)) as u8
    out[1] = (0x80 | ((cp >> 12) & 0x3F)) as u8
    out[2] = (0x80 | ((cp >> 6) & 0x3F)) as u8
    out[3] = (0x80 | (cp & 0x3F)) as u8
    Some(4)
}

// Appends Unicode scalar value `cp` as UTF-8 to `buf`. Returns false and
// leaves `buf` unchanged if `cp` is not a valid Unicode scalar value.
pub fn push_char(buf: &mut [u8; >..], cp: u32) -> bool {
    var tmp: [u8; 4] = [0; 4]
    match encode_char(cp, &mut tmp) {
        Some(n) => {
            var i: usize = 0
            while i < n {
                buf.push(tmp[i])
                i += 1
            }
            true
        }
        None => false,
    }
}

// Number of Unicode scalar values in `s`, or None if `s` is not valid UTF-8.
pub fn char_count(s: &[u8]) -> Option<usize> {
    var i: usize = 0
    var n: usize = 0
    while i < s.len() {
        match decode_char(&s[i..s.len()]) {
            Some((_, step)) => {
                i += step
                n += 1
            }
            None => return None,
        }
    }
    Some(n)
}

// ---- comparison -------------------------------------------------------------

// Lexicographic unsigned-byte comparison of `a` and `b`.
pub fn cmp(a: &[u8], b: &[u8]) -> Ordering {
    let min_len = if a.len() < b.len() { a.len() } else { b.len() }
    var i: usize = 0
    while i < min_len {
        if a[i] < b[i] { return Ordering.Less }
        if a[i] > b[i] { return Ordering.Greater }
        i += 1
    }
    if a.len() < b.len() {
        Ordering.Less
    } else if a.len() > b.len() {
        Ordering.Greater
    } else {
        Ordering.Equal
    }
}

// Lexicographic comparison as -1, 0, or 1.
pub fn cmp_i8(a: &[u8], b: &[u8]) -> i8 {
    match cmp(a, b) {
        Ordering.Less => -1,
        Ordering.Equal => 0,
        Ordering.Greater => 1,
    }
}

// ---- search, split and trim -------------------------------------------------

// Index of the first occurrence of byte `b` in `s`.
pub fn find_byte(s: &[u8], b: u8) -> Option<usize> {
    find(s, b)
}

// Index of the last occurrence of byte `b` in `s`.
pub fn rfind_byte(s: &[u8], b: u8) -> Option<usize> {
    var i = s.len()
    while i > 0 {
        i -= 1
        if s[i] == b { return Some(i) }
    }
    None
}

// Index of the first occurrence of `needle` inside `haystack`.
// An empty needle matches at index 0.
pub fn find_bytes(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.len() == 0 { return Some(0) }
    if needle.len() > haystack.len() { return None }
    let limit = haystack.len() - needle.len()
    var i: usize = 0
    while i <= limit {
        var j: usize = 0
        while j < needle.len() && haystack[i + j] == needle[j] {
            j += 1
        }
        if j == needle.len() { return Some(i) }
        i += 1
    }
    None
}

// Index of the last occurrence of `needle` inside `haystack`.
// An empty needle matches at haystack.len().
pub fn rfind_bytes(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.len() == 0 { return Some(haystack.len()) }
    if needle.len() > haystack.len() { return None }
    var i = haystack.len() - needle.len() + 1
    while i > 0 {
        i -= 1
        var j: usize = 0
        while j < needle.len() && haystack[i + j] == needle[j] {
            j += 1
        }
        if j == needle.len() { return Some(i) }
    }
    None
}

// Whether `haystack` contains the byte subsequence `needle`.
pub fn contains(haystack: &[u8], needle: &[u8]) -> bool {
    find_bytes(haystack, needle).is_some()
}

// Whether `s` contains byte `b`.
pub fn contains_byte(s: &[u8], b: u8) -> bool {
    find(s, b).is_some()
}

// Splits `s` at the first occurrence of separator byte `sep`, returning
// (before, after) without the separator.
pub fn split_once(s: &[u8], sep: u8) -> Option<(&[u8], &[u8])> {
    match find(s, sep) {
        Some(idx) => Some((&s[0..idx], &s[idx + 1..s.len()])),
        None => None,
    }
}

// Splits `s` at the first occurrence of separator slice `sep`, returning
// (before, after) without the separator.
pub fn split_once_bytes(s: &[u8], sep: &[u8]) -> Option<(&[u8], &[u8])> {
    match find_bytes(s, sep) {
        Some(idx) => Some((&s[0..idx], &s[idx + sep.len()..s.len()])),
        None => None,
    }
}

// `s` without leading ASCII spaces, tabs, CR, or LF.
pub fn trim_start(s: &[u8]) -> &[u8] {
    var lo: usize = 0
    while lo < s.len() && is_ascii_whitespace(s[lo]) {
        lo += 1
    }
    &s[lo..s.len()]
}

// `s` without trailing ASCII spaces, tabs, CR, or LF.
pub fn trim_end(s: &[u8]) -> &[u8] {
    var hi = s.len()
    while hi > 0 && is_ascii_whitespace(s[hi - 1]) {
        hi -= 1
    }
    &s[0..hi]
}

// Removes `prefix` from the front of `s` if present.
pub fn strip_prefix(s: &[u8], prefix: &[u8]) -> Option<&[u8]> {
    if !starts_with(s, prefix) { return None }
    Some(&s[prefix.len()..s.len()])
}

// Removes `suffix` from the end of `s` if present.
pub fn strip_suffix(s: &[u8], suffix: &[u8]) -> Option<&[u8]> {
    if !ends_with(s, suffix) { return None }
    Some(&s[0..s.len() - suffix.len()])
}

// ---- ASCII predicates and case helpers --------------------------------------

pub fn is_ascii(s: &[u8]) -> bool {
    for b in s {
        if b >= 0x80 { return false }
    }
    true
}

pub fn is_ascii_digit(b: u8) -> bool { b >= 48 && b <= 57 }

pub fn is_ascii_hex_digit(b: u8) -> bool {
    (b >= 48 && b <= 57) || (b >= 65 && b <= 70) || (b >= 97 && b <= 102)
}

pub fn is_ascii_upper(b: u8) -> bool { b >= 65 && b <= 90 }

pub fn is_ascii_lower(b: u8) -> bool { b >= 97 && b <= 122 }

pub fn is_ascii_alpha(b: u8) -> bool { is_ascii_upper(b) || is_ascii_lower(b) }

pub fn is_ascii_alnum(b: u8) -> bool { is_ascii_alpha(b) || is_ascii_digit(b) }

pub fn is_ascii_whitespace(b: u8) -> bool { b == 32 || b == 9 || b == 13 || b == 10 }

pub fn to_ascii_lower_byte(b: u8) -> u8 {
    if is_ascii_upper(b) { b + 32 } else { b }
}

pub fn to_ascii_upper_byte(b: u8) -> u8 {
    if is_ascii_lower(b) { b - 32 } else { b }
}

// Case-insensitive ASCII equality.
pub fn eq_ignore_ascii_case(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if to_ascii_lower_byte(a[i]) != to_ascii_lower_byte(b[i]) { return false }
        i += 1
    }
    true
}

// ---- additional builders and parsers ----------------------------------------

pub fn push_ascii_lower(buf: &mut [u8; >..], s: &[u8]) {
    for b in s { buf.push(to_ascii_lower_byte(b)) }
}

pub fn push_ascii_upper(buf: &mut [u8; >..], s: &[u8]) {
    for b in s { buf.push(to_ascii_upper_byte(b)) }
}

pub fn push_u64(buf: &mut [u8; >..], v: u64) {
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
        buf.push(digits[n])
    }
}

pub fn push_i64(buf: &mut [u8; >..], v: i64) {
    if v < 0 {
        buf.push(45)
        push_u64(buf, (0 -% v) as u64)
    } else {
        push_u64(buf, v as u64)
    }
}

pub fn push_join(buf: &mut [u8; >..], a: &[u8], sep: &[u8], b: &[u8]) {
    push_bytes(buf, a)
    push_bytes(buf, sep)
    push_bytes(buf, b)
}

// Signed decimal u32/i32/u64 and hex parsers.
pub fn parse_i32(s: &[u8]) -> Option<i32> {
    if s.len() == 0 { return None }
    var neg = false
    var start: usize = 0
    if s[0] == 45 {
        neg = true
        start = 1
    } else if s[0] == 43 {
        start = 1
    }
    if start >= s.len() { return None }
    let mag = match parse_u32(&s[start..s.len()]) {
        Some(v) => v,
        None => return None,
    }
    if neg {
        if mag > 2147483648 { return None }
        Some((0 -% mag) as i32)
    } else {
        if mag > 2147483647 { return None }
        Some(mag as i32)
    }
}

pub fn parse_u64(s: &[u8]) -> Option<u64> {
    if s.len() == 0 { return None }
    var v: u64 = 0
    for c in s {
        if c < 48 || c > 57 { return None }
        match v *? 10 {
            Some(m) => match m +? (c - 48) as u64 {
                Some(n) => { v = n }
                None => return None,
            },
            None => return None,
        }
    }
    Some(v)
}

pub fn parse_hex_u32(s: &[u8]) -> Option<u32> {
    if s.len() == 0 || s.len() > 8 { return None }
    var v: u32 = 0
    for c in s {
        let d: u32 = if c >= 48 && c <= 57 {
            (c - 48) as u32
        } else if c >= 65 && c <= 70 {
            (c - 55) as u32
        } else if c >= 97 && c <= 102 {
            (c - 87) as u32
        } else {
            return None
        }
        v = (v << 4) | d
    }
    Some(v)
}
