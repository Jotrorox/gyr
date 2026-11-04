// mote: check
// Only an Atomic<bool> is a flag to wait on.
static COUNT: Atomic<u8> = Atomic.new(0)

async fn later() {
    // error@+1: 'wait' waits on an Atomic<bool> flag, not Atomic<u8>
    await COUNT.wait()
}
