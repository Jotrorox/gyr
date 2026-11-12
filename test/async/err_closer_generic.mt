// mote: ir
// A generic closer must take the struct itself, with type arguments the
// value's type tells: release<T, U>(b: Box<T>) leaves U unknown, so
// Box<u16> has no closer the cancel glue can call.
affine struct Box<T> { v: T }

fn make<T>(v: T) -> Box<T> { Box { v: v } }

fn release<T, U>(b: Box<T>) {
    let Box { v } = b
}

static GO: Atomic<bool> = Atomic.new(false)

async fn keep(b: Box<u16>) {
    // error@+1: cancelling keep at point 0 would drop 'b' of affine type Box<u16>, which has no close or release function in its module
    await GO.wait()
    b.leak()
}

async fn main() {
    let h = await spawn keep(make(7 as u16))
    h.cancel()
}
