// mote: check
// A Busy may be held whole across an await (cancelling there closes both
// files) and then taken apart field by field.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)

async fn two(a: File, b: File) {
    close(a)
    close(b)
}

async fn main() {
    spawn two(open(), open()).or_else {
        await GO.wait()
        close(it.b)
        close(it.a)
    }
}
