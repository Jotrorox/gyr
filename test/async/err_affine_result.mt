// mote: ir
// A task's result waits in its slot until it is joined, and a reused slot
// would drop it: a spawned function may not return an affine value.
affine struct File { fd: u8 }

fn make() -> File { File { fd: 1 } }

async fn opener() -> File { make() }

async fn main() {
    // error@+1: spawning async fn opener, whose result has affine type File, is not supported by the Phase 1 async lowering
    let h = await spawn opener()
    let f = await h
    f.leak()
}
