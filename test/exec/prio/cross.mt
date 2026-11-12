// mote: size --tasks
// What crosses levels (docs/exec.md §15.5), on the high executor and
// thread mode's: a high task spawned by a low one (main), with_timeout
// inside it, its own growing array (a data stack of its context), a
// Channel from it to a low task, a Mutex the low task holds across an
// await while the high task waits for it (priority inversion, bounded by
// the low task's hold: no deadlock), and a low task the high one spawns.
// cross.run.sim: GPIO25 toggles at the timeout (1 ms after the start) and
// when the lock comes (2 ms after the low task took it); DONE holds the
// Channel's 3 and the spawned task's 100.
use exec.full.{Channel, Mutex, Signal, with_timeout}
use hal.{gpio, timer}

static CH: Channel<u32, 4> = Channel.new()
static LOCK: Mutex<u32> = Mutex.new()
static GO: Signal<u32> = Signal.new()
static DONE: Atomic<u32> = Atomic.new(0)

#[executor(priority = high)]
async fn fast(led: gpio.Output) {
    var l = led
    match await with_timeout(1.ms(), GO.wait()) {
        Ok(_) => {}
        Err(_) => l.toggle(),
    }
    var xs: [u32; >..] = [1, 2, 3]
    let _ = CH.try_send(xs.len() as u32)
    let g = await LOCK.lock()
    let v = g.value()
    v = v + 1
    g.release()
    l.toggle()
    spawn back()
    l.leak()
}

async fn slow() {
    let g = await LOCK.lock()
    await timer.after(2.ms())
    g.release()
    let n = await CH.recv()
    DONE.add(n)
}

async fn back() {
    DONE.add(100)
}

async fn main() {
    spawn slow()
    spawn fast(gpio.pin(GPIO25).output())
}
