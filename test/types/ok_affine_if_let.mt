// mote: check
// `if let` binds the affine payload it matches; the other case holds
// nothing affine (None, or an Ok of u8), so nothing is dropped.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}
fn maybe(ok: bool) -> Option<File> {
    if ok { Some(open()) } else { None }
}
fn get(ok: bool) -> Result<u8, File> {
    if ok { Ok(1) } else { Err(open()) }
}

fn main() {
    if let Some(f) = maybe(true) { close(f) }
    if let Err(f) = get(false) { close(f) }
}
