// mote: prof --host linux-aarch64 --samples lines.samples
// SIGPROF is the profiler's signal (docs/prof.md §2): a program that
// handles it cannot be profiled, and its profiling image is refused when
// it is built.

static FIRED: Atomic<u8> = Atomic.new(0)

#[isr(SIGPROF)]
fn on_prof() {
    FIRED.store(1)
}

fn main() -> u8 { FIRED.load() }
