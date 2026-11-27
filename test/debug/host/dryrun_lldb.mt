// mote: debug --dry-run --host macos-aarch64 --debugger lldb
// The same for lldb on macOS (docs/debug.md §14.5): the Mach-O built with
// its DWARF in a dSYM beside it, lldb with an init script that loads it and
// sources the printer file in lldb's own commands (command regex).
struct Node {
    key: i16,
}

static pool: Pool(Node, 4) = Pool.new()

fn main() {
    pool.push(Node { key: 7 })
}
