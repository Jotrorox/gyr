// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    // error@+1: 'f' is consumed inside a loop, so the next iteration would use it again
    let f = open()
    for i in 0..3 { close(f) }
}
