// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    var f = open()
    // error@+1: assigning to 'f' drops the affine value it holds; consume it first
    f = open()
    close(f)
}
