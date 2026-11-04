// mote: ir
// The cancel glue closes structs, tuples, Option and Result; an array of
// affine values held at an await is not something Phase 1 closes.
affine struct File { fd: u8 }

fn make() -> File { File { fd: 1 } }

fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)

async fn both(fs: [File; 2]) {
    // error@+1: cancelling both at point 0 would have to close 'fs' of type [File; 2], which is not supported by the Phase 1 async lowering
    await GO.wait()
    let [a, b] = fs
    close(a)
    close(b)
}

async fn main() {
    let h = await spawn both([make(), make()])
    h.cancel()
}
