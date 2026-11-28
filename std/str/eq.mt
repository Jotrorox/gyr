// std.str's eq, a file of its own so that a host has its own (eq.host.mt,
// docs/stacks.md §8.2).

// Whether a and b hold the same bytes.
pub fn eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() { return false }
    var i: usize = 0
    while i < a.len() {
        if a[i] != b[i] { return false }
        i += 1
    }
    true
}
