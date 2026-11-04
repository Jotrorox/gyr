// mote: check
// A spawn's Result holds the affine argument when no slot is free, so it
// must be handled, like any affine value.
affine struct File { fd: i32 }
fn open() -> File { File { fd: 3 } }

async fn serve(f: File) { f.leak() }
async fn main() {
    // error@+1: the result of this spawn is dropped, but its error Busy<serve> holds the affine arguments when no slot is free; handle it with .or_else { ... } or match, or write 'await spawn' to wait for a slot
    spawn serve(open())
}
