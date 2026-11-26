// mote: build --host linux-aarch64 -o /dev/null
// [target] link = "static" with an import is refused, with the reason: only
// the system's loader binds an extern "C" function (docs/host.md §19.1).
use c.m

fn main() -> u8 {
    if m.hypot(3.0, 4.0) == 5.0 { 0 } else { 1 }
}
