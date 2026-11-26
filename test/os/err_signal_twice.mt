// mote: check --host macos-aarch64
// One handler per signal (docs/host.md §16): a second #[isr(SIGINT)] fn in
// the module is refused, naming the first.
static N: Atomic<u8> = Atomic.new(0)

#[isr(SIGINT)]
fn first() {
    N.store(1)
}

// error@+1: signal 'SIGINT' already has a handler, 'first'
#[isr(SIGINT)]
fn second() {
    N.store(2)
}

fn main() -> u8 { N.load() }
