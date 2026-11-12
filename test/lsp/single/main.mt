// mote: check
// A program outside any project (docs/lsp.md §4.1): the LSP session
// imports.lsp opens its module util before it, and finds that this file's
// check is the one that loads util.
use util

static var OUT: u8 = 0

fn main() -> never {
    loop {
        OUT = util.twice(21)
    }
}
