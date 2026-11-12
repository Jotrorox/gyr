// mote: check --locked
// --locked refuses a dependency mote.lock does not record (docs/deps.md
// §5): gauge is in the lock, meter is not.
// error@2: --locked: dependency 'meter' (path "../meter") is not in mote.lock; run once without --locked to record it

fn main() -> never {
    loop {}
}
