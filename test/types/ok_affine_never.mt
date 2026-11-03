// mote: check
// A path that never returns need not consume it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn reset() -> never { loop {} }
fn main(bad: bool) {
    let f = open()
    if bad { reset() }
    close(f)
}
