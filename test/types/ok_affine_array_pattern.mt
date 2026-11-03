// mote: check
// An array of affine values is taken apart with a pattern.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn main() -> i32 {
    let xs = [open(), open()]
    let [x, y] = xs
    close(x) + close(y)
}
