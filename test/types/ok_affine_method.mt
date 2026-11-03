// mote: check
// A function in the type's module that takes it by value is a method.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    let f = open()
    let n = size(&f)
    f.close()
}
