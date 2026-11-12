// mote: check
// A project that depends on itself (docs/deps.md §2).
// error@2: dependency cycle: 'me' is the project itself

fn main() -> never {
    loop {}
}
