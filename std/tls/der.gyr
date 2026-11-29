// std.tls: the DER reader under the X.509 parser and the ECDSA signature
// (ITU-T X.690 §10, the distinguished rules): one tag-length-value at a
// time, as offsets into the bytes it was given, nothing copied.

// A TLV: its tag byte, where its contents start, their length, and
// where the TLV ends (start + len).
pub struct DerTlv {
    pub tag: u8,
    pub start: usize,
    pub len: usize,
    pub end: usize,
}

// The TLV at d[at..], or None when it is not distinguished DER or runs
// past d: a tag of one byte (the high-tag form is refused), a length in
// the short form below 128 and in the long form only when it must be,
// with at most three length bytes and no leading zero.
pub fn der_read(d: &[u8], at: usize) -> Option<DerTlv> {
    if at + 2 > d.len() {
        return None
    }
    let tag = d[at]
    if (tag & 0x1f) == 0x1f {
        return None
    }
    let l0 = d[at + 1] as usize
    var start = at + 2
    var len: usize = 0
    if l0 < 0x80 {
        len = l0
    } else {
        let nb = l0 & 0x7f
        if nb == 0 || nb > 3 || start + nb > d.len() || d[start] == 0 {
            return None
        }
        for i in 0..nb {
            len = (len << 8) | d[start + i] as usize
        }
        start += nb
        if len < 0x80 {
            return None
        }
        if nb > 1 && len < (1 << ((nb - 1) * 8)) {
            return None
        }
    }
    if len > d.len() - start {
        return None
    }
    Some(DerTlv { tag: tag, start: start, len: len, end: start + len })
}

// The TLV at d[at..] if its tag is tag and it ends by end.
pub fn der_expect(d: &[u8], at: usize, end: usize, tag: u8) -> Option<DerTlv> {
    match der_read(d, at) {
        Some(t) => if t.tag != tag || t.end > end { None } else { Some(t) },
        None => None,
    }
}
