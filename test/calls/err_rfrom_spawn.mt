// mote: check
// doc.pdf: the chain "may not cross … a spawn" (docs/calls.md §5): a
// spawned task runs on after the frame that spawned it, so a return from
// it could reach no active call; an await is refused the same way, since
// an async fn's frame is a state machine the discriminant cannot cross.
// Both name the frame: the async fn, at the spawn or the call.
enum E { Bad }

fn check(x: u8) -> u8 {
    if x == 0 {
        return E.Bad from serve
    }
    x
}

#[pool(2)]
async fn worker(x: u8) {
    let y = check(x)
}

async fn helper(x: u8) -> u8 {
    check(x)
}

async fn serve(x: u8) -> Result<u8, E> {
    // error@+1: 'return ... from serve' cannot cross a spawn: 'worker' runs as a task of its own (worker -> check)
    spawn worker(x)
    // error@+1: 'return ... from serve' cannot cross an await: 'helper' is async (helper -> check)
    let y = await helper(x)
    Ok(check(y))
}

async fn main() {
    let r = await serve(1)
}
