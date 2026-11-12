// mote: check
// Characters beyond ASCII before an error on its line (docs/lsp.md §3):
// é is 2 bytes and 1 UTF-16 unit, 😀 is 4 bytes and 2. The sessions
// utf16.lsp and utf8.lsp place the error by each encoding.
fn show(s: Str, v: u8) {}

fn main() -> never {
    loop {
        // error@+1: expected u8, found bool
        show("é😀", true)
    }
}
