// mote: check
// There are three executor levels (docs/exec.md §15.1): low, mid, high.
// error@+1: #[executor(priority = highest)]: there are three executor levels, low (thread mode, the default), mid and high (docs/exec.md §15)
#[executor(priority = highest)]
async fn motor() {}

// error@+1: #[executor(priority = 3)]: there are three executor levels, low (thread mode, the default), mid and high (docs/exec.md §15)
#[executor(priority = 3)]
async fn fourth() {}

async fn main() {
    spawn motor()
    spawn fourth()
}
