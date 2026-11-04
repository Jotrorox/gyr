// mote: ir --after async --verify
// An instance of a generic async fn: in pass<T>, x has the generic type
// T, which the type checker cannot call affine; in the instance
// pass<File> it is, so pass<File>.cancel closes x both before the first
// poll and at its await. hold owns the future of pass<File> (made, not yet
// awaited) at its first await, so cancelling hold there cancels that
// nested future, which closes the File it holds.
affine struct File { fd: u8 }

fn open() -> File { File { fd: 3 } }

fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)

async fn pass<T>(x: T) -> T {
    await GO.wait()
    x
}

async fn hold(f: File) {
    let later = pass(f)
    await GO.wait()
    let g = await later
    close(g)
}

async fn main() {
    match spawn hold(open()) {
        Ok(h) => h.cancel(),
        Err(b) => close(b.f),
    }
}
