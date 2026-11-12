// mote: size --tasks
// select with any number of arms on the full executor (docs/async.md §8,
// docs/exec.md §14.8), with_timeout and join. The arms are polled in
// order and the first ready one wins; the others are cancelled with
// their glue: the five-arm select's losing guarded() arm holds the Mutex
// across an await, and its cancel glue releases the guard (try_lock
// succeeds after it).
use exec.full.{Channel, Mutex, Signal, join, with_timeout}
use fmt
use hal.{gpio, pcint, timer, uart}

static SIG: Signal<u8> = Signal.new()
static CH: Channel<u8, 4> = Channel.new()
static MX: Mutex<u8> = Mutex.new()

async fn guarded(d: Duration) -> u8 {
    let g = await MX.lock()
    await timer.after(d)
    g.release()
    4
}

async fn main() {
    var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
    let btn = gpio.pin(GPIO2).input(pullup)
    pcint.enable(btn, edge = falling)
    // with_timeout: no press within 10 ms, then a press at 30 ms within 50 ms
    match await with_timeout(10.ms(), btn.edge(falling)) {
        Ok(_) => log.info("pressed"),
        Err(_) => log.info("timeout"),
    }
    match await with_timeout(50.ms(), btn.edge(falling)) {
        Ok(_) => log.info("pressed"),
        Err(_) => log.info("timeout"),
    }
    // join: both run meanwhile, so 8 ms in all, not 13
    let (a, b) = await join(timer.after(5.ms()), guarded(8.ms()))
    log.info("joined {}", b)
    // three arms: the 1 ms timer wins
    let k: u8 = select {
        _ = timer.after(3.ms()) => 1,
        _ = timer.after(1.ms()) => 2,
        _ = btn.edge(falling) => 3,
    }
    log.info("select3 {}", k)
    // five arms: the Channel has a value, so arm 5 wins at once over the
    // others, which are cancelled; guarded() had taken the lock
    let _ = CH.try_send(9)
    let j: u8 = select {
        _ = timer.after(5.ms()) => 1,
        _ = timer.after(2.ms()) => 2,
        v = SIG.wait() => v,
        v = guarded(20.ms()) => v,
        v = CH.recv() => v,
    }
    log.info("select5 {}", j)
    match MX.try_lock() {
        Some(g) => {
            log.info("guard released")
            g.release()
        }
        None => log.info("guard leaked"),
    }
    // five arms again: the 2 ms timer wins; guarded() is cancelled while
    // it waits with the lock held, and its glue gives the lock back
    let m: u8 = select {
        _ = timer.after(5.ms()) => 1,
        _ = timer.after(2.ms()) => 2,
        v = SIG.wait() => v,
        v = guarded(20.ms()) => v,
        v = CH.recv() => v,
    }
    log.info("select5 {}", m)
    match MX.try_lock() {
        Some(g) => {
            log.info("guard released")
            g.release()
        }
        None => log.info("guard leaked"),
    }
    loop {
        await timer.after(1.s())
    }
}
