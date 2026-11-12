// mote: check
// What crosses must be flat (docs/cores.md §4): the type checker walks a
// shared static's type arguments for references, at any depth, and names
// the field path of the first.
use sync.Spsc

struct Slice {
    len: u8,
    data: &[u8],
}

struct Msg {
    id: u16,
    body: [Slice; 2],
}

// error@+1: 'mail' crosses cores, and what crosses must be flat, with no reference at any depth: Msg.body[_].data is a reference (docs/cores.md §4)
static mail: shared Spsc<Msg, 4> = Spsc.new()

core 1 {
    loop {
        _ = mail.try_pop()
    }
}

fn main() -> never {
    loop {}
}
