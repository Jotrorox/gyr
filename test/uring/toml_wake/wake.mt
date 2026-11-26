// mote: size
// [target] wake = "epoll" in mote.toml: the executor's wake source is
// epoll, the fallback, as mote size's last line says (docs/os.md §3.4).
use hal.timer

async fn main() {
    await timer.after(1.ms())
}
