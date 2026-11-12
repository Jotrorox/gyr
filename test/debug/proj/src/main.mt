// mote: debug --dry-run
// [debug] target and debugger of mote.toml (docs/debug.md §7.1).
fn main() -> never {
    var n: u32 = 0
    loop {
        n +%= 1
        RESETS_RESET = n
    }
}
