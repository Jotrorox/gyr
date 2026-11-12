// mote: size --tasks
// A dynamic pool needs the full executor: the micro executor has no
// pools that grow (docs/exec.md §14.9).
use hal.timer

#[pool(dynamic, stack = clients)]
async fn client() {
    await timer.after(1.ms())
}

async fn main() {
    // error@+1: #[pool(dynamic, stack = …)] on async fn client needs the full executor, [std] exec = "full" in mote.toml: the micro executor has no dynamic pools
    let _ = spawn client()
}
