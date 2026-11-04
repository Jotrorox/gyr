// mote: check
// Without a device there is no device prelude (docs/manifest.md §1): the
// manifest's names are not defined.
fn main() {
    // error@+1: 'falling' is not defined
    let e = falling
}
