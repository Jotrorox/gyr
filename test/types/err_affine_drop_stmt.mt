// mote: check
// A statement whose affine value nobody takes drops it.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }

fn main() {
    // error@+1: this drops a value of affine type File; pass it on, close it or call .leak()
    open()
}
