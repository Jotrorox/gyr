// std.str's eq on a host (docs/stacks.md §8.2): no byte loop. Two loads
// from each side that overlap cover every length from 4 to 16: two words
// from 8 to 16, two 32-bit loads from 4 to 7, the first, middle and last
// byte under 4; past 16, two words at a time, the last two overlapping
// the ones before them, as an extend copies (§8.1). A host's loads take
// any alignment, and no address computed here passes the end of either
// slice, so the additions wrap (`+%`) without a check.
use hal.host

// Whether a and b hold the same bytes.
pub fn eq(a: &[u8], b: &[u8]) -> bool {
    let n = a.len()
    if n != b.len() { return false }
    if n == 0 { return true }
    let pa = host.addr(a)
    let pb = host.addr(b)
    if n >= 8 {
        if n > 16 {
            var i: usize = 0
            while i +% 16 < n {
                let d = (host.mem_word(pa +% i) ^ host.mem_word(pb +% i)) | (host.mem_word(pa +% i +% 8) ^ host.mem_word(pb +% i +% 8))
                if d != 0 { return false }
                i +%= 16
            }
            let e = pa +% n -% 16
            let f = pb +% n -% 16
            return ((host.mem_word(e) ^ host.mem_word(f)) | (host.mem_word(e +% 8) ^ host.mem_word(f +% 8))) == 0
        }
        let t = n -% 8
        return ((host.mem_word(pa) ^ host.mem_word(pb)) | (host.mem_word(pa +% t) ^ host.mem_word(pb +% t))) == 0
    }
    if n >= 4 {
        let t = n -% 4
        return ((host.mem_u32(pa) ^ host.mem_u32(pb)) | (host.mem_u32(pa +% t) ^ host.mem_u32(pb +% t))) == 0
    }
    let m = n >> 1
    let l = n -% 1
    ((host.mem_u8(pa) ^ host.mem_u8(pb)) | (host.mem_u8(pa +% m) ^ host.mem_u8(pb +% m)) | (host.mem_u8(pa +% l) ^ host.mem_u8(pb +% l))) == 0
}
