// mote: check
// A Busy held whole across a select is fine: cancelling there closes both
// fields, and after the select each field is consumed once.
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
        select {
            _ = GO.wait() => {}
            _ = STOP.wait() => {}
        }
        close(it.a)
        close(it.b)
    }
}
