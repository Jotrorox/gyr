// mote: build --target esp32c6 -o /dev/null
// The LP core's 16 KB hold its image, statics, stack and the shared
// statics together (docs/cores.md §11): a 17 000-byte table does not fit.
const TABLE: [u8; 17000] = [7; 17000]

core lp {
    var i: usize = 0
    var sum: u32 = 0
    loop {
        sum +%= TABLE[i] as u32
        i = (i + 1) % 17000
    }
}

fn main() -> never {
    core.lp.start()
    loop {}
}
