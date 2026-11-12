// mote: size --stacks
// The scratch loop (docs/stacks.md §9; the Goose README's example of
// "freeing a value is one store"): every record gets a scratch array,
// declared in the loop body; the end of each iteration resets the top to
// the mark, one store, so the stack never holds more than one iteration's
// scratch. Ten records of up to eight bytes: proven at 10 bytes (length
// and elements), no per-push check.
static var checksum: u16 = 0

fn record(i: u8) -> u8 { (i *% 7) & 7 }

fn main() {
    for i in 0..10 {
        var scratch: [u8; >..] = []
        for k in 0..8 {
            if k < record(i) { scratch.push(i +% k) }
        }
        for b in scratch { checksum +%= b as u16 }
    }
    assert(checksum == 224)
}
