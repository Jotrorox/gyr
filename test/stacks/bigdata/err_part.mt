// mote: check
// [memory] data = "96 KB" reads, but a part's region is at most 65535
// bytes (docs/stacks.md §5): the error is at mote.toml's value. A host's
// reservation of a checked stack may be up to 1024 GB (docs/host.md §13.1).
fn main() {
    var xs: [u8; >..] = []
    xs.push(1)
}
