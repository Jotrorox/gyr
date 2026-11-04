// mote: ir
// The micro executor runs at most 8 tasks: async main's slot and every
// static slot, pools included, count (docs/async.md §6).
#[pool(8)]
async fn worker() {}

async fn main() {
    // error@+1: the program needs 9 task slots, more than the micro executor's ASYNC_MAX_TASKS (8)
    spawn worker()
}
