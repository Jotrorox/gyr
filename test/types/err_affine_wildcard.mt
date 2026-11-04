// mote: check
// `_` binds nothing, so matching an affine value by value with it drops
// the value.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}
fn get(ok: bool) -> Result<u8, File> {
    if ok { Ok(1) } else { Err(open()) }
}

fn main() {
    match get(false) {
        Ok(v) => {}
        // error@+1: '_' drops a value of affine type File; bind it and consume it
        Err(_) => {}
    }
}
