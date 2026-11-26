// mote: check
// [target] wake = "io_uring" for macos-aarch64, whose manifest lists
// kqueue alone: refused at mote.toml's line, naming what it lists
// (docs/os.md §3.4).
async fn main() {}
