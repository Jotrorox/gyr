// std.str's views (docs/stacks.md §8.2): comparison, search, split, trim,
// ASCII case and numbers, over byte slices in RAM or flash. A view is a
// slice of the bytes it looks at: nothing here copies, and what a function
// returns is part of what it was given. The UTF-8 side is str.utf8.

// How two byte strings compare: by their bytes, unsigned, then by length.
pub enum Ordering {
    Less,
    Equal,
    Greater,
}

// ---- comparison --------------------------------------------------------------------

pub fn cmp(a: &[u8], b: &[u8]) -> Ordering {
    let n = if a.len() < b.len() { a.len() } else { b.len() }
    var i: usize = 0
    while i < n {
        if a[i] != b[i] { return if a[i] < b[i] { Ordering.Less } else { Ordering.Greater } }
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

// a before b, as cmp orders them.
pub fn less(a: &[u8], b: &[u8]) -> bool {
    match cmp(a, b) {
        Ordering.Less => true,
        _ => false,
    }
}

// Equal but for the case of ASCII letters.
pub fn eq_ignore_case(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if lower(a[i]) != lower(b[i]) { return false }
        i += 1
    }
    true
}

// ---- search ------------------------------------------------------------------------

// The index of the last b in s.
pub fn rfind(s: &[u8], b: u8) -> Option<usize> {
    var i = s.len()
    while i > 0 {
        i -= 1
        if s[i] == b { return Some(i) }
    }
    None
}

fn at(h: &[u8], i: usize, n: &[u8]) -> bool {
    var j: usize = 0
    while j < n.len() {
        if h[i + j] != n[j] { return false }
        j += 1
    }
    true
}

// The index of the first n in h; an empty n is found at 0.
pub fn find_str(h: &[u8], n: &[u8]) -> Option<usize> {
    if n.len() > h.len() { return None }
    var i: usize = 0
    while i + n.len() <= h.len() {
        if at(h, i, n) { return Some(i) }
        i += 1
    }
    None
}

// The index of the last n in h; an empty n is found at h.len().
pub fn rfind_str(h: &[u8], n: &[u8]) -> Option<usize> {
    if n.len() > h.len() { return None }
    var i = h.len() - n.len() + 1
    while i > 0 {
        i -= 1
        if at(h, i, n) { return Some(i) }
    }
    None
}

// Whether n occurs in h.
pub fn contains(h: &[u8], n: &[u8]) -> bool { find_str(h, n).is_some() }

// How many times n occurs in h, the occurrences not overlapping (n not empty).
pub fn count_str(h: &[u8], n: &[u8]) -> usize {
    if n.len() == 0 { return 0 }
    var c: usize = 0
    var i: usize = 0
    while i + n.len() <= h.len() {
        if at(h, i, n) {
            c += 1
            i += n.len()
        } else {
            i += 1
        }
    }
    c
}

// ---- split -------------------------------------------------------------------------

// Pieces of a view, one at a time:
//
//     var it = str.split(line, b',')
//     while let Some(field) = it.next() { … }
//
// split and split_str give every piece between separators, empty ones
// too ("a,,b" is "a", "", "b"; "" is one empty piece); lines gives each
// line without its "\n" or "\r\n", and no piece after a last newline;
// fields gives the runs of bytes between ASCII blanks, never an empty one.
// A Split keeps its view, so on a part whose flash is a space of its own
// (docs/avr.md §2) the view is in RAM: a string literal goes into an array
// first. The separator is kept by value, at most SEP_MAX bytes.
pub const SEP_MAX: usize = 16

pub struct Split {
    s: &[u8],
    sep: [u8; 16],
    sep_len: usize,
    at: usize,
    mode: u8,     // 0 a byte, 1 a string, 2 lines, 3 fields
}

fn split_of(s: &[u8], mode: u8, b: u8) -> Split {
    var sp = Split { s: s, sep: [0; 16], sep_len: 1, at: 0, mode: mode }
    sp.sep[0] = b
    sp
}

pub fn split(s: &[u8], sep: u8) -> Split { split_of(s, 0, sep) }

// Split at each sep, a string of 1 to SEP_MAX bytes (a longer one is cut
// to its first SEP_MAX).
pub fn split_str(s: &[u8], sep: &[u8]) -> Split {
    var sp = split_of(s, 1, 0)
    var i: usize = 0
    while i < sep.len() && i < SEP_MAX {
        sp.sep[i] = sep[i]
        i += 1
    }
    sp.sep_len = if i == 0 { 1 } else { i }
    sp
}

pub fn lines(s: &[u8]) -> Split { split_of(s, 2, 10) }

pub fn fields(s: &[u8]) -> Split { split_of(s, 3, 32) }

// The next piece, or None after the last.
pub fn next(sp: &mut Split) -> Option<&[u8]> {
    let s = sp.s
    let n = s.len()
    if sp.mode == 3 {
        var a = sp.at
        while a < n && blank(s[a]) { a += 1 }
        if a >= n {
            sp.at = n
            return None
        }
        var e = a
        while e < n && !blank(s[e]) { e += 1 }
        sp.at = e
        return Some(&s[a..e])
    }
    if sp.at > n || (sp.mode == 2 && sp.at == n) { return None }
    let a = sp.at
    var e = a
    var skip: usize = 1
    if sp.mode == 1 {
        skip = sp.sep_len
        while e + skip <= n && !at(s, e, &sp.sep[0..skip]) { e += 1 }
        if e + skip > n { e = n }
    } else {
        while e < n && s[e] != sp.sep[0] { e += 1 }
    }
    sp.at = e + skip
    var end = e
    if sp.mode == 2 && end > a && s[end - 1] == 13 { end -= 1 }
    Some(&s[a..end])
}

// s at the first sep: the bytes before it and after it.
pub fn split_once(s: &[u8], sep: u8) -> Option<(&[u8], &[u8])> {
    match find(s, sep) {
        Some(i) => Some((&s[0..i], &s[i + 1..s.len()])),
        None => None,
    }
}

// s at the last sep.
pub fn rsplit_once(s: &[u8], sep: u8) -> Option<(&[u8], &[u8])> {
    match rfind(s, sep) {
        Some(i) => Some((&s[0..i], &s[i + 1..s.len()])),
        None => None,
    }
}

// ---- trim --------------------------------------------------------------------------

// s without the blanks (space, tab, CR, LF) at its start.
pub fn trim_start(s: &[u8]) -> &[u8] {
    var lo: usize = 0
    while lo < s.len() && blank(s[lo]) { lo += 1 }
    &s[lo..s.len()]
}

// s without the blanks at its end.
pub fn trim_end(s: &[u8]) -> &[u8] {
    var hi = s.len()
    while hi > 0 && blank(s[hi - 1]) { hi -= 1 }
    &s[0..hi]
}

// s without the bytes b at either end.
pub fn trim_byte(s: &[u8], b: u8) -> &[u8] {
    var lo: usize = 0
    var hi = s.len()
    while lo < hi && s[lo] == b { lo += 1 }
    while hi > lo && s[hi - 1] == b { hi -= 1 }
    &s[lo..hi]
}

// s without p in front, or None when it does not start with p.
pub fn strip_prefix(s: &[u8], p: &[u8]) -> Option<&[u8]> {
    if !starts_with(s, p) { return None }
    Some(&s[p.len()..s.len()])
}

// s without p at its end, or None.
pub fn strip_suffix(s: &[u8], p: &[u8]) -> Option<&[u8]> {
    if !ends_with(s, p) { return None }
    Some(&s[0..s.len() - p.len()])
}

// ---- ASCII -------------------------------------------------------------------------

pub fn is_digit(b: u8) -> bool { b >= 48 && b <= 57 }

pub fn is_alpha(b: u8) -> bool { (b | 32) >= 97 && (b | 32) <= 122 }

pub fn is_alnum(b: u8) -> bool { is_digit(b) || is_alpha(b) }

pub fn is_hex(b: u8) -> bool { is_digit(b) || ((b | 32) >= 97 && (b | 32) <= 102) }

pub fn is_blank(b: u8) -> bool { blank(b) }

// Every byte below 0x80.
pub fn is_ascii(s: &[u8]) -> bool {
    for b in s {
        if b >= 0x80 { return false }
    }
    true
}

pub fn lower(b: u8) -> u8 { if b >= 65 && b <= 90 { b + 32 } else { b } }

pub fn upper(b: u8) -> u8 { if b >= 97 && b <= 122 { b - 32 } else { b } }

// ---- numbers -----------------------------------------------------------------------

// The signed decimal number s spells ('-' or '+' in front), or None.
pub fn parse_i32(s: &[u8]) -> Option<i32> {
    if s.len() == 0 { return None }
    let neg = s[0] == 45
    let start: usize = if neg || s[0] == 43 { 1 } else { 0 }
    let m = match parse_u32(&s[start..s.len()]) {
        Some(v) => v,
        None => return None,
    }
    if neg {
        if m > 2147483648 { return None }
        Some((0 -% m) as i32)
    } else {
        if m > 2147483647 { return None }
        Some(m as i32)
    }
}

// The decimal number s spells, up to u64's largest.
pub fn parse_u64(s: &[u8]) -> Option<u64> {
    if s.len() == 0 { return None }
    var v: u64 = 0
    for c in s {
        if !is_digit(c) { return None }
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

// The hexadecimal number s spells (either case, at most eight digits).
pub fn parse_hex(s: &[u8]) -> Option<u32> {
    if s.len() == 0 || s.len() > 8 { return None }
    var v: u32 = 0
    for c in s {
        if !is_hex(c) { return None }
        let d = if is_digit(c) { c - 48 } else { (c | 32) - 87 }
        v = (v << 4) | (d as u32)
    }
    Some(v)
}

// ---- builders ----------------------------------------------------------------------

// Appends v in decimal.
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

// Appends v in decimal, with a '-' when it is negative.
pub fn push_i64(buf: &mut [u8; >..], v: i64) {
    if v < 0 {
        buf.push(45)
        push_u64(buf, 0 -% (v as u64))
    } else {
        push_u64(buf, v as u64)
    }
}

// Appends s with its ASCII letters in lower case.
pub fn push_lower(buf: &mut [u8; >..], s: &[u8]) {
    for b in s { buf.push(lower(b)) }
}

// Appends s with its ASCII letters in upper case.
pub fn push_upper(buf: &mut [u8; >..], s: &[u8]) {
    for b in s { buf.push(upper(b)) }
}

// Appends s with each `old` replaced by `new` (old not empty).
pub fn push_replace(buf: &mut [u8; >..], s: &[u8], old: &[u8], new: &[u8]) {
    var i: usize = 0
    while i < s.len() {
        if old.len() > 0 && i + old.len() <= s.len() && at(s, i, old) {
            push_bytes(buf, new)
            i += old.len()
        } else {
            buf.push(s[i])
            i += 1
        }
    }
}
