// mote: check --host macos-aarch64
// What a signal's handler shares with the rest of the program is an
// Atomic<T> or a Critical<T> (docs/os.md §10): a plain static var, which
// main may be halfway through updating when the signal comes, is refused.
static var COUNT: u32 = 0

#[isr(SIGTERM)]
fn on_term() {
    // error@+1: ISR 'on_term' touches static var 'COUNT' (on_term -> COUNT); data an ISR shares must be an Atomic<T> or a Critical<T>
    COUNT += 1
}

fn main() -> u32 { COUNT }
