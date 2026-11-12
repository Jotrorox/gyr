// mote: check
// Packages are layers: a cycle is refused, naming the chain (docs/deps.md
// §2).
// error@2: dependency cycle: ping -> pong -> ping
use ping

fn main() -> never {
    loop {}
}
