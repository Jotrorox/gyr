// mote: size --std ../../../std
// The high executor runs in PendSV's handler (docs/exec.md §15.2): a
// program that binds PENDSV too has two handlers for it.
#[isr(PENDSV)]
// error@+1: vector PENDSV has two handlers: pendsv, and the high executor's exec.full.run_high, which a task with #[executor(priority = high)] puts there
fn pendsv() {}

#[executor(priority = high)]
async fn motor() {}

async fn main() {
    spawn motor()
}
