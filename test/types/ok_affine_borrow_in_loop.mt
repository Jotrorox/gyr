// mote: check
// Borrowing in a loop is fine; it is consumed once after.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

fn main(n: u8) -> i32 {
    let f = open()
    var total: i32 = 0
    var i: u8 = 0
    while i < n {
        total += size(&f)
        i += 1
    }
    close(f) + total
}
