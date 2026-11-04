// mote: build --target attiny85 --asm
// async fn main is task 0 of the micro executor (docs/exec.md §1): the
// reset starts exec.micro.run, whose loop polls main (inlined into it,
// docs/passes.md §9) until main's flag wait is met, and sleeps in
// power-down between rounds (no task can wait for time: TIMER0_OVF is
// not bound, docs/exec.md §4).
static FLAG: Atomic<bool> = Atomic.new(false)

async fn main() {
    await FLAG.wait()
}
