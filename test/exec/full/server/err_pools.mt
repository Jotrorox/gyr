// mote: check
// #[pool(dynamic, stack = …)] names a stack of mote.toml's [memory] stacks,
// which holds that one pool (docs/stacks.md §11.1).
use hal.timer

#[pool(dynamic, stack = clients)]
async fn client() {
    await timer.after(1.ms())
}

// error@+1: the stack 'clients' holds the pool of async fn client already; a pinned stack holds one pool for the program's life (docs/stacks.md §11.1)
#[pool(dynamic, stack = clients)]
async fn other() {
    await timer.after(1.ms())
}

// error@+1: no stack 'workers' in mote.toml: name it in [memory], as in stacks = { workers = "1 KB" }
#[pool(dynamic, stack = workers)]
async fn worker() {
    await timer.after(1.ms())
}

// error@+1: #[pool(dynamic)] names the stack its instances come from: #[pool(dynamic, stack = NAME)], NAME in mote.toml's [memory] stacks
#[pool(dynamic)]
async fn nameless() {
    await timer.after(1.ms())
}

async fn main() {
    let _ = spawn client()
    let _ = spawn other()
    let _ = spawn worker()
    let _ = spawn nameless()
}
