// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(c: bool) {
    let f = open()
    // error@+1: returning here while 'f' still holds an affine File; consume it first
    if c { return }
    close(f)
}
