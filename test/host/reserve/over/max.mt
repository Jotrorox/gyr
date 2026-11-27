// mote: size --stacks --host macos-aarch64
// An extend past an array's max (docs/stacks.md §8.1): one compare for
// all its elements, `n <= max - len`, the trap a push past the max gives.
fn main() -> u8 {
    var xs: [u8; >..] = [] max = 8
    xs.extend(b"abcde")
    xs.extend(b"fgh")
    xs.extend(b"i")
    xs[0]
}
