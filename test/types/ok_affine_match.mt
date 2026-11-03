// mote: check
// Every arm consumes it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(code: u8) {
    let f = open()
    match code {
        0 => close(f),
        _ => {
            f.leak()
            0
        }
    }
}
