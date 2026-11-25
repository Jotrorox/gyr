// mote: size --stacks --host macos-aarch64
// The reservation err_va.mt's linux-aarch64 refuses (docs/host.md §13.1):
// 300 GB for each checked stack is within half of macos-aarch64's address
// space (HOST.va_bits 47: 2^46 bytes), so it is taken; no page of it is
// committed until a push touches it.
fn main() -> u8 {
    var xs: [u8; >..] = []
    var i: u32 = 0
    while i < 10 {
        xs.push(1)
        i = i + 1
    }
    xs.len() as u8
}
