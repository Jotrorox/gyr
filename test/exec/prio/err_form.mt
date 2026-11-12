// mote: check
// #[executor] goes on a spawned async fn, with its level (docs/exec.md
// §15.1).
// error@+1: #[executor] places an async fn's tasks on an executor; fn work is not async
#[executor(priority = high)]
fn work() {}

// error@+1: #[executor] names a task's level: #[executor(priority = low | mid | high)]
#[executor(high)]
async fn motor() {}

// error@+1: async fn main is the first task of thread mode's executor; #[executor(priority = …)] goes on the tasks it spawns
#[executor(priority = high)]
async fn main() {
    work()
    spawn motor()
}
