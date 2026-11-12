// mote: ir --after async --verify
// A generic affine struct's closer (docs/async.md §7): Box<T>'s close is
// generic, close<T>(b: Box<T>), and cancelling hold<u16> at its await
// closes the Box<u16> it owns with the instance close<u16>, which the
// pass lowers then (a Mutex's Guard<T> and hal.dma's Transfer<T, n> are
// closed so).
affine struct Box<T> { v: T }

fn make<T>(v: T) -> Box<T> { Box { v: v } }

fn close<T>(b: Box<T>) {
    let Box { v } = b
}

static GO: Atomic<bool> = Atomic.new(false)

async fn hold<T>(b: Box<T>) {
    await GO.wait()
    close(b)
}

async fn main() {
    match spawn hold(make(7 as u16)) {
        Ok(h) => h.cancel(),
        Err(b) => close(b.b),
    }
}
