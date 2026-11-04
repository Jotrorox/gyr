// mote: check
// Through a reference `_` drops nothing: the value stays with its owner.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}
fn code(r: &Result<u8, File>) -> u8 {
    match r {
        Ok(v) => v,
        Err(_) => 0,
    }
}

fn main() {
    let r: Result<u8, File> = Err(open())
    let n = code(&r)
    match r {
        Ok(v) => {}
        Err(f) => close(f),
    }
}
