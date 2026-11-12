// mote: size --tasks
// doc.pdf's `latest.changed()` (docs/exec.md §14.7): two tasks wait on the
// Watch itself, each for a value set after its wait began, and log what
// they get; a receiver keeps what it saw between its waits (r.newer()).
// And a Mutex's guard (a generic struct, Guard<u8>, whose closer
// release<T> the cancel glue now calls, docs/async.md §7): held across an
// await in with_timeout's arm, given back when the timeout cancels it.
use exec.full.{Mutex, Watch, with_timeout}
use fmt
use hal.{timer, uart}

static LATEST: Watch<u8> = Watch.new()
static MX: Mutex<u8> = Mutex.new()
static LOG: Atomic<u8> = Atomic.new(0)

async fn reader(id: u8) {
    var i: u8 = 0
    while i < 2 {
        let v = await LATEST.changed()
        LOG.store(id * 16 + v)
        i += 1
    }
}

async fn holder() -> u8 {
    let g = await MX.lock()
    let v = g.value()
    v = 7
    await timer.after(50.ms())
    g.release()
    1
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    var r = LATEST.receiver()
    spawn reader(1)
    spawn reader(2)
    await timer.after(2.ms())
    LATEST.set(3)
    await timer.after(2.ms())
    log.info("got {}", LOG.load())
    LATEST.set(4)
    await timer.after(2.ms())
    log.info("got {}", LOG.load())
    log.info("receiver {}", await r.newer())
    match await with_timeout(5.ms(), holder()) {
        Ok(_) => log.info("held"),
        Err(_) => log.info("timeout"),
    }
    match MX.try_lock() {
        Some(g) => {
            let v: u8 = g.value()
            log.info("guard released, value {}", v)
            g.release()
        }
        None => log.info("still held"),
    }
    loop {
        await timer.after(1.s())
    }
}
