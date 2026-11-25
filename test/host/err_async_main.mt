// mote: check --host linux-x86_64
// async fn main runs on the hosted executor (docs/exec.md §16) on the
// AArch64 hosts; the x86-64 backend does not build it yet (Phase 4 task
// 69), so on an x86-64 host it is refused at the front end, before
// anything of the executor is loaded (docs/host.md §14). test/os/ runs it
// on macos-aarch64 and linux-aarch64.
static var out: u8 = 0

async fn work() -> u8 { 3 }

async fn main() {
    out = await work()
}
