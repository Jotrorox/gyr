// mote: parse
// A project with a git dependency that is never fetched: test/deps.sh
// opens it in mote lsp (test/deps/lsp/unfetched.lsp) with an empty
// MOTE_HOME, and mote lsp does not fetch (docs/deps.md §4). Only parsed
// here, since a check would fetch.
use blink

fn main() -> never {
    loop {}
}
