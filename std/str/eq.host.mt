// std.str's eq on a host (docs/stacks.md §8.2): a word at a time, the
// last word overlapping the one before it, as an extend copies (§8.1); a
// host's loads take any alignment. Under 8 bytes, a byte at a time.
use hal.host

// Whether a and b hold the same bytes.
pub fn eq(a: &[u8], b: &[u8]) -> bool {
    let n = a.len()
    if n != b.len() { return false }
    if n < 8 {
        var i: usize = 0
        while i < n {
            if a[i] != b[i] { return false }
            i += 1
        }
        return true
    }
    let pa = host.addr(a)
    let pb = host.addr(b)
    var i: usize = 0
    while i + 8 < n {
        if host.mem_word(pa + i) != host.mem_word(pb + i) { return false }
        i += 8
    }
    host.mem_word(pa + n - 8) == host.mem_word(pb + n - 8)
}
