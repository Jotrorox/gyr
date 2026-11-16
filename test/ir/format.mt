// mote: ir --after lower --verify
// A format call (docs/fmt.md §9.3): fmt.write's format string and
// arguments become the block of its last parameter, one conversion per
// piece on the Writer, in order: add_str of each run of text ("{{" is one
// brace), add_u32 of the u16 widened, add_q of the q<8,8>'s raw bits with
// its 8 fraction bits, add_str of the slice, add_bool. write itself is
// expanded in place (it takes a block), so line() holds the Writer.
use fmt

fn line(out: &mut [u8], seq: u16, temp: q<8, 8>, name: &[u8]) -> usize {
    match fmt.write(out, "{{\"seq\": {}, \"c\": {}}} {} {}", seq, temp, name, seq > 9) {
        Ok(n) => n,
        Err(full) => full.needed,
    }
}
