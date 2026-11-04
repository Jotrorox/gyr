// mote: check
// A Critical<T> has get and set, nothing else (docs/exec.md §12); doc.pdf
// shows no other method, and `with` is not in Phase 1.
static c: Critical<u16> = Critical.new(0)

fn main() -> never {
    // error@+1: Critical<u16> has no method 'frobnicate' (it has get and set)
    loop { c.frobnicate(1, 2, 3) }
}
