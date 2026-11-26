// mote: check --host macos-aarch64
// A UDP socket of std.os is affine (docs/os.md §5): closing it twice is
// the affine checker's error.
use os.socket
use os.socket.udp

fn main() {
    let u = udp.bind(socket.localhost(0)).unwrap()
    udp.close(u)
    // error@+1: 'u' is used after it was consumed
    udp.close(u)
}
