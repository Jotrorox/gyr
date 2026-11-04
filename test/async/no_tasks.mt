// mote: size --tasks
// A library of async functions (no main) has machines but no tasks:
// nothing spawns them, so nothing has a slot.
static GO: Atomic<bool> = Atomic.new(false)

async fn wait_go() { await GO.wait() }
