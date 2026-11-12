// mote: check --exec micro
// The micro executor has one level (docs/exec.md §15.1).
// error@+1: #[executor(priority = high)] needs the full executor, and this program does not run it (the micro executor has one level): async fn main and [std] exec = "full" in mote.toml
#[executor(priority = high)]
async fn motor() {}

async fn main() {
    spawn motor()
}
