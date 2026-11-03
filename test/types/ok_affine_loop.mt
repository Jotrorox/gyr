// mote: check
// A value made inside the loop is consumed inside it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main() {
    for i in 0..3 {
        let f = open()
        close(f)
    }
}
