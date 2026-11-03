// mote: check
// Consumed before an early return and after.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(c: bool) -> i32 {
    let f = open()
    if c { return close(f) }
    close(f)
}
