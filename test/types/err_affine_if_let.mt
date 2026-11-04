// mote: check
// `if let Ok(v) = r` on a Result whose Err holds an affine value drops it
// when the pattern does not match.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn get(ok: bool) -> Result<u8, File> {
    if ok { Ok(1) } else { Err(open()) }
}

fn main() {
    // error@+1: this drops the Err value, of affine type File, when the pattern does not match; use match to handle both cases
    if let Ok(v) = get(true) {}
}
