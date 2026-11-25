// mote: size --stacks --host macos-aarch64
// Growth past a data stack's reservation (docs/host.md §13.1, Phase 4 task
// 73): [memory] data reserves 1 MB for the one checked stack, and nothing
// compares the top with it: the push after the 131072nd u64 stores into
// the guard above the reservation, and the trap names data stack 0, on
// both hosts and in every build (test/host/reserve/run.sh runs it against
// over.HOST.expected). Here, the layout: the reservation, its guard.
fn main() -> u8 {
    var xs: [u64; >..] = []
    var i: u64 = 0
    while i < 1 << 30 {
        xs.push(i)
        i = i + 1
    }
    1
}
