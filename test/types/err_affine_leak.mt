// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    // error@+1: 'f' holds an affine value that is not consumed on every path; pass it on, close it or call .leak()
    let f = open()
}
