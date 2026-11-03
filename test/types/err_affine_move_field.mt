// mote: check
// Moving an affine value out of a field would leave the struct holding a
// consumed value; the second close of p.a would go unnoticed.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn main() -> i32 {
    let p = Pair { a: open(), b: open() }
    // error@+1: cannot move an affine value out of a field; destructure the struct instead (let Name { field, .. } = value)
    let n = close(p.a)
    p.leak()
    n
}
