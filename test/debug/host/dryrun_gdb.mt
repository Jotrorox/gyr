// mote: debug --dry-run --host linux-aarch64 --debugger gdb
// What mote debug runs for a host program (docs/debug.md §14.5): the image
// built with its DWARF, gdb with an init script that loads it, sources the
// pretty-printer file (plain gdb commands: a string view, an fd, a pool's
// link) and breaks at main. --dry-run builds in a directory of its own and
// prints the debugger, its command line, the script and the printers.
struct Node {
    key: i16,
}

static pool: Pool(Node, 4) = Pool.new()

fn main() {
    pool.push(Node { key: 7 })
}
