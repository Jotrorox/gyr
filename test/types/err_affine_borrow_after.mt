// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    let f = open()
    close(f)
    // error@+1: 'f' is used after it was consumed
    let n = size(&f)
}
