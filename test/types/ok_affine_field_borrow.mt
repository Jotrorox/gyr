// mote: check
// Borrowing a field, or reading a plain field of an affine part, moves nothing.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn size(f: &File) -> i32 { f.fd }

fn main() -> i32 {
    let p = Pair { a: open(), b: open() }
    let n = size(&p.a) + p.b.fd
    let Pair { a, b } = p
    close(a) + close(b) + n
}
