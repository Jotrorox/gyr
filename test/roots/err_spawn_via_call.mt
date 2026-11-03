// mote: check
// A function that spawns with its parameter passes the rule to its callers.
async fn worker(x: &mut u8) { x = 1 }

async fn start(x: &mut u8) { spawn worker(x) }

async fn other() {
    var y: u8 = 0
    // error@+1: the call of 'start' passes a reference to local 'y' to a spawned task, which may outlive it
    await start(&mut y)
}
