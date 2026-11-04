// mote: check
// A Busy's affine fields are consumed one by one, but a suspension point
// needs all of them or none: cancelling there closes a value whole, and
// would close a consumed field again.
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
        close(it.a)
        // error@+1: 'it.a' is consumed but 'it.b' is still owned here; a suspension point needs all of a Busy, or none of it
        await GO.wait()
        close(it.b)
    }
}
