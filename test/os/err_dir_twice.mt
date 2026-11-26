// mote: check --host macos-aarch64
// A Dir is affine (docs/os.md §4.1): closing it twice, or reading it
// after the close, is the affine checker's error at compile time.
use os.dir

fn main() {
    var d = dir.open("/tmp").unwrap()
    dir.close(d).unwrap()
    var name: [u8; 64] = [0; 64]
    // error@+1: 'd' is used after it was consumed
    let _ = dir.next(&mut d, &mut name)
}
