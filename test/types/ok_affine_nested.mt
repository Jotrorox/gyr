// mote: check
// An affine struct may hold affine fields.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

affine struct Conn { f: File, port: u16 }
fn shut(c: Conn) -> i32 {
    let Conn { f, port } = c
    close(f)
}
