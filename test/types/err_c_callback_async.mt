// mote: check
// A #[c_callback] fn may not await (docs/cabi.md §6): C calls a function
// that returns when it is done.
#[c_callback]
// error@+1: #[c_callback] fn tick is async; C calls a function that returns when it is done
async fn tick() {}
