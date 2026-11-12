// mote: size --tasks
// A sequential array walked across awaits (docs/enums.md §8): the task's
// local [Ev..; ..32] and the element reference next_variant steps live in
// its state while the timer runs, so the walk resumes where it stopped;
// the payload it edits in place is in the state's copy of the array.
use hal.timer

enum Ev { Tick, Add(u16), Scale(u8, u8) }

static var done: Atomic<bool> = Atomic.new(false)
static var total: Atomic<u16> = Atomic.new(0)

async fn walk() {
    var evs: [Ev..; ..32] = [Ev.Add(5), Ev.Tick, Ev.Scale(2, 3), Ev.Add(7)]
    var t: u16 = 0
    for e in &mut evs {
        await timer.after(1.ms())
        match e {
            Ev.Add(v) => {
                v += 1
                t += v
            }
            Ev.Scale(a, b) => {
                t += a as u16 * b as u16
            }
            Ev.Tick => {}
        }
    }
    for e in &evs {
        match e {
            Ev.Add(v) => {
                t += v
            }
            _ => {}
        }
    }
    total.store(t)
    done.store(true)
}

async fn main() {
    spawn walk()
    while !done.load() {
        await timer.after(1.ms())
    }
    assert(total.load() == 6 + 6 + 8 + 6 + 8)
}
