// mote: check
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }
enum E { Bad, Worse }
fn parse(b: u8) -> Result<u8, E> {
    if b > 9 { return Err(E.Bad) }
    Ok(b)
}

fn main() -> Result<u8, E> {
    let f = open()
    // error@+1: '?' may return early while 'f' still holds an affine File; consume it first
    let v = parse(1)?
    close(f)
    Ok(v)
}
