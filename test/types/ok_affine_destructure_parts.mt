// mote: check
// Destructuring consumes the struct and binds each part, once.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn main() -> i32 {
    let p = Pair { a: open(), b: open() }
    let Pair { a, b } = p
    close(a) + close(b)
}
