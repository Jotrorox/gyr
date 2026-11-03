// mote: check
// Nor out of an array element.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
affine struct Pair { a: File, b: File }

fn main() -> i32 {
    let xs = [open(), open()]
    // error@+1: cannot move an affine value out of an element; take the array apart with a pattern instead ([a, b] = value)
    let n = close(xs[0])
    let [x, y] = xs
    close(x) + close(y) + n
}
