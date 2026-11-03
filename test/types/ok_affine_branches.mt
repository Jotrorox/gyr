// mote: check
// Each branch consumes it once, by close or by leak.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(c: bool) {
    let f = open()
    if c {
        close(f)
    } else {
        f.leak()
        0
    }
}
