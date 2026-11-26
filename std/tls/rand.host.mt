// std.tls's random bytes on a host (docs/tls.md §8): the operating
// system's generator, through os.sys (arc4random_buf on macOS, getrandom
// on Linux).
use os.sys

async fn random(out: &mut [u8]) { sys.random(out) }
