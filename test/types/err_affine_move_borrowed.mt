// mote: check
// Not out of a borrowed struct either: the owner still holds it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn take(p: &Pair) -> i32 {
    // error@+1: cannot move an affine value out of a field; destructure the struct instead (let Name { field, .. } = value)
    close(p.a)
}
fn main() -> i32 { 0 }
