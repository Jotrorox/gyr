// mote: check
// A format call (docs/fmt.md §9): the format string and its arguments
// stand where a #[format] function declares its last parameter, a block
// on a Writer (fmt.write, fmt.text) or a Text<n>; the call has the
// function's own result type.
use fmt

fn line(out: &mut [u8], seq: u16, temp: q<8, 8>, name: &[u8]) -> Result<usize, fmt.Full> {
    fmt.write(out, "{{\"seq\": {}, \"c\": {}}} from {}", seq, temp, name)
}

fn short(seq: u16) -> fmt.Text<12> { fmt.text("seq {}", seq) }

fn named(ok: bool) -> usize {
    let t = fmt.text(n = 8, "{}", ok)
    t.bytes().len()
}
