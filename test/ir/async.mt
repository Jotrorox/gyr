// mote: ir --after lower --verify
// The pre-lowering async form that task 13 turns into state machines:
// calling an async fn makes a future; `await` is an await_point (a
// terminator naming the block to resume in) and an await_take there;
// spawn names its site and writes its Result<Handle, Busy> in place, and
// `await spawn` (wait) gives the handle; select is a terminator with one
// block per arm, each of which takes its future's result and cancels the
// others.
// Atomic<bool>.wait() is the leaf wait: a future made by an intrinsic.
enum E { Timeout }

static READY: Atomic<bool> = Atomic.new(false)

async fn read() -> u8 { 1 }
async fn worker() -> u8 { 7 }
async fn blink(n: u8) {}
async fn get() -> Result<u8, E> { Ok(1) }

async fn twice() -> u8 {
    let a = await read()
    let b = read().await
    a +% b
}

async fn both() -> Result<u8, E> {
    let a = await get()?
    let b = (await get())?
    Ok(a +% b)
}

async fn main() {
    spawn blink(3)
    let r = match spawn worker() {
        Ok(h) => await h,
        Err(b) => 0,
    }
    let slot = await spawn worker()
    slot.cancel()
    select {
        a = read() => { await blink(a) }
        b = worker() => {}
    }
    loop {
        let x = await read()
        if x == r { continue }
        break
    }
}

fn sync_read() -> u8 { read().block() }

async fn ready() { await READY.wait() }
fn sync_ready() { READY.wait().block() }
