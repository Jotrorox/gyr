// mote: check
// A [deps] tag longer than mote keeps one: an error naming the length at
// its line of mote.toml, never a tag cut short and fetched (docs/deps.md §2).
// error@2: dependency 'a': tag is longer than 127 bytes

fn main() -> never {
    loop {}
}
