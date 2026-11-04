// mote: ir --after async --verify -v
// Cancellation glue (docs/async.md §7). Each cancel function switches on
// the tag: at START it closes the affine parameters, at a point it first
// cancels the nested futures live there (guarded holds a File of its own,
// so worker.cancel calls guarded.cancel), then closes what is owned there:
// an Option<File> only when it is Some, a (File, u8) element by element.
// spawner waits for a slot of keeper with a File as the argument; if it is
// cancelled while waiting, the File in the waiting spawn's argument is
// closed. A machine with nothing to close needs no cancel function: step
// has none, and a cancelled step is simply dead. main closes worker's
// arguments itself when its spawn finds no free slot (Err(Busy)).
affine struct File { fd: u8 }

fn open() -> File { File { fd: 3 } }

fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)

async fn step() { await GO.wait() }

async fn guarded() {
    let f = open()
    await step()
    close(f)
}

async fn worker(maybe: Option<File>, pair: (File, u8)) {
    await guarded()
    match maybe {
        Some(f) => close(f),
        None => {}
    }
    let (g, n) = pair
    close(g)
}

#[pool(1)]
async fn keeper(f: File) {
    await step()
    close(f)
}

async fn spawner() {
    let k = await spawn keeper(open())
}

async fn main() {
    match spawn worker(Some(open()), (open(), 1)) {
        Ok(w) => if let Ok(s) = spawn spawner() {
            await step()
            w.cancel()
            s.cancel()
        },
        Err(b) => {  // no slot: the arguments come back
            if let Some(f) = b.maybe { close(f) }
            let (g, n) = b.pair
            close(g)
        }
    }
}
