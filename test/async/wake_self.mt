// mote: stack --target rp2040 --exec micro
// wait_ref.mt on the micro executor (Phase 3 task 48 found it): a flag
// reached through a parameter makes every store of true to an
// Atomic<bool> a wake, and the async pass must not add one after
// wake()'s own store of its flag, or wake calls itself and mote stack
// refuses the recursion.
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
