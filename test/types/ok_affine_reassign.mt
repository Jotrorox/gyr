// mote: check
// A consumed variable may hold a new value.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    var f = open()
    close(f)
    f = open()
    close(f)
}
