// mote: check
// Returning it or handing it on consumes it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn pass(f: File) -> File { f }
fn keep(f: File) -> Option<File> { Some(f) }
fn main() {
    let f = pass(open())
    let g = f
    close(g)
}
