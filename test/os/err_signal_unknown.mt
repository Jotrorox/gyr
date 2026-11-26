// mote: check --host linux-aarch64
// A host's vector table is its manifest's SIGNALS (docs/host.md §16): an
// #[isr] fn names one of them, and a name that is not there is refused at
// the attribute.
static N: Atomic<u8> = Atomic.new(0)

// error@+1: 'SIGWINCH' is not a signal of linux-aarch64; SIGNALS in hal.hosts.linux_aarch64 lists them
#[isr(SIGWINCH)]
fn on_winch() {
    N.store(1)
}

fn main() -> u8 { N.load() }
