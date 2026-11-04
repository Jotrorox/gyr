// mote: check
// A select is a suspension point like an await: a Busy with one field
// consumed and another still owned there is refused, because cancelling
// at the select would close the consumed field again.
affine struct File { fd: u8 }
fn open() -> File { File { fd: 1 } }
fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)
static STOP: Atomic<bool> = Atomic.new(false)

async fn two(a: File, b: File) {
    close(a)
    close(b)
}

async fn main() {
    spawn two(open(), open()).or_else {
        close(it.a)
        // error@+1: 'it.a' is consumed but 'it.b' is still owned here; a suspension point needs all of a Busy, or none of it
        select {
            _ = GO.wait() => {}
            _ = STOP.wait() => {}
        }
        close(it.b)
    }
}
