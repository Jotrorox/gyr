// mote: check --target atmega328p --exec full
// An AVR part has no software interrupt for a priority executor: its
// manifest names no EXECUTORS (docs/exec.md §15.2, docs/manifest.md §21).
// error@+1: #[executor(priority = mid)]: atmega328p names no software interrupt for the mid executor (EXECUTORS in its manifest, docs/manifest.md §21), so it runs one level
#[executor(priority = mid)]
async fn logger() {}

async fn main() {
    spawn logger()
}
