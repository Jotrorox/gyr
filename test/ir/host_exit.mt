// mote: ir --host macos-aarch64 --after inline --verify
// hal.host's process built-ins (docs/host.md §9.1, docs/ir.md §4):
// exit(status) is `intrinsic exit` and a trap that is never reached;
// mem_u8 and mem_word, a load at an address the OS gave, are a cast and
// a load; addr a cast of a slice's first element's address.
use hal.host

static var BUF: [u8; 4] = [1, 2, 3, 4]

fn main() -> u8 {
    let a = host.addr(&BUF)
    let b = host.mem_u8(a + 1)
    let w = host.mem_word(host.ARGS[1])
    if w == 0 {
        host.exit(b as i32)
    }
    b
}
