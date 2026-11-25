// mote: size --host linux-aarch64
// A program with statics (docs/host.md §10): a second PT_LOAD, read and
// write, its initialised bytes in the file and the zeroed ones only in
// memory, beside hello's single one.
static var COUNT: u32 = 7
static var BUF: [u8; 64] = [0; 64]

fn main() -> u8 {
    var i: usize = 0
    while i < 64 {
        BUF[i] = (i % 3) as u8
        i += 1
    }
    COUNT += BUF[5] as u32
    COUNT as u8
}
