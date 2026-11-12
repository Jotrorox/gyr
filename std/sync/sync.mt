// sync on a part with one core (docs/cores.md §4): a Spsc, a shared
// Channel and a shared Watch carry flat values from one core's program to
// another's, so there is nothing for them to do here, and the front end
// refuses a program that uses them on a part whose CAPS has fewer than two
// cores, before anything is resolved. The Cortex-M parts' are sync.arm.mt;
// the declarations below only let a `use sync.Spsc` bind while the front
// end finds out the part's family (docs/manifest.md §19).

pub const REQUIRES: Str = "cores"

pub struct Spsc<T, N: usize> {
    buf: [T; N],
}

pub struct Channel<T, N: usize> {
    buf: [T; N],
}

pub struct Watch<T> {
    val: T,
}

pub struct Seen {
    at: u32,
}
