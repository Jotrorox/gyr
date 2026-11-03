// mote: check
// An Option of an affine value is affine; each arm consumes it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(c: bool) -> i32 {
    let o: Option<File> = if c { Some(open()) } else { None }
    match o {
        Some(f) => close(f),
        None => 0,
    }
}
