// mote: ir --after async --verify
// A flag reached through a parameter cannot be computed again after the
// await, so its address is a field of the state (flag0, docs/async.md
// §9); a reference to a static can (it is `global` again after the
// point, no field). The select's losing arm is cancelled in the winning
// arm's block: guard owns a File, so its cancel function closes it. A
// Result<File, u8> owned at a point is closed in the variant its tag
// names.
affine struct File { fd: u8 }

fn open() -> File { File { fd: 3 } }

fn close(f: File) {
    let File { fd } = f
}

static GO: Atomic<bool> = Atomic.new(false)
static STOP: Atomic<bool> = Atomic.new(false)
static COUNT: Atomic<u8> = Atomic.new(0)

async fn on(flag: &Atomic<bool>) { await flag.wait() }

async fn guard() {
    let f = open()
    await GO.wait()
    close(f)
}

async fn counter() {
    let c = &COUNT
    await on(&GO)
    c.add(1)
}

async fn race(r: Result<File, u8>) {
    select {
        _ = guard() => {}
        _ = STOP.wait() => {}
    }
    await GO.wait()
    match r {
        Ok(f) => close(f),
        Err(_) => {}
    }
}

async fn main() {
    spawn counter()
    match spawn race(Ok(open())) {
        Ok(h) => h.cancel(),
        Err(b) => match b.r {
            Ok(f) => close(f),
            Err(_) => {}
        },
    }
}
