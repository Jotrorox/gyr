// mote: check
// A block's last expression is its value: taken by a binding or returned,
// it is not dropped.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}
fn pick(c: bool) -> File {
    if c { open() } else { File { fd: 2 } }
}

fn main() {
    let f = {
        let g = open()
        g
    }
    close(f)
    close(pick(true))
}
