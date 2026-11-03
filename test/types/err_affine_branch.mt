// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(c: bool) {
    let f = open()
    // error@+1: 'f' is consumed on some paths through this if but not on others
    if c { close(f) }
}
