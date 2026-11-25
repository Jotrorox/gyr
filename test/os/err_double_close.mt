// mote: check --host macos-aarch64
// A File owns an affine descriptor (docs/os.md §4): closing it twice is
// the affine checker's error at compile time.
use os.file

fn main() {
    let f = file.create("/tmp/mote-os-twice").unwrap()
    let _ = file.close(f)
    // error@+1: 'f' is used after it was consumed
    let _ = file.close(f)
}
