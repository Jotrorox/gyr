// std.str's byte search, a file of its own so that a host has its own
// (find.host.mt, docs/stacks.md §8.2).

// The index of the first b in s.
pub fn find(s: &[u8], b: u8) -> Option<usize> { find_from(s, b, 0) }

// The index of the first b in s at or after start (None when start is at or
// past the end).
pub fn find_from(s: &[u8], b: u8, start: usize) -> Option<usize> {
    let i = index_from(s, b, start)
    if i < s.len() { Some(i) } else { None }
}

// find_from's index, or s.len() for none (no Option for a caller of its
// own module to unpack: Split's next).
fn index_from(s: &[u8], b: u8, start: usize) -> usize {
    var i = start
    while i < s.len() {
        if s[i] == b { return i }
        i += 1
    }
    s.len()
}
