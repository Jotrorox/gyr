// mote: check
// Handing it to a task consumes it.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }
fn close(f: File) -> i32 {
    let File { fd } = f
    fd
}
fn size(f: &File) -> i32 { f.fd }

async fn serve(f: File) { f.leak() }
async fn main() {
    spawn serve(open())
}
