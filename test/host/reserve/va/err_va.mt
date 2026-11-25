// mote: check --host linux-aarch64
// The data stacks' reservations against the host's address space (docs/
// host.md §13.1): mote.toml reserves 300 GB for each checked stack, and
// together with its guard that is more than half of linux-aarch64's
// (HOST.va_bits 39: 2^38 bytes), so the error is at mote.toml's value.
// ok_va.mt is the same reservation on macos-aarch64 (2^46 bytes).
fn main() -> u8 {
    var xs: [u8; >..] = []
    var i: u32 = 0
    while i < 10 {
        xs.push(1)
        i = i + 1
    }
    xs.len() as u8
}
