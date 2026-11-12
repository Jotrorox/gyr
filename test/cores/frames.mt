// mote: size
// Two cores, frames through a ring (docs/cores.md §10): core 0 produces
// FRAMES frames of six words, each with its sequence number and a sum,
// into a shared Spsc of two (a ring in SRAM: elements of 24 bytes), and
// counts on its pins what it pushed (GPIO1 toggles) and what it dropped
// because core 1 was behind (GPIO4 toggles); core 1 takes each frame with
// .block(), checks its sum and its order, and toggles GPIO2 for a good
// one or drives GPIO3 high for a bad one. The scripts set the two speeds:
// GPIO10 high slows core 1 by 40 us a frame, GPIO11 high slows core 0
// by 40 us. Every frame pushed is consumed, in order and whole, and every
// frame offered is pushed or dropped: GPIO1 + GPIO4 = FRAMES, GPIO2 =
// GPIO1, GPIO3 low (run.sh checks the sums on both parts).
use hal.gpio
use sync.Spsc

const FRAMES: u32 = 40

struct Frame {
    seq: u32,
    words: [u32; 4],
    sum: u32,
}

static frames: shared Spsc<Frame, 2> = Spsc.new()

core 1 {
    let good = gpio.pin(GPIO2).output()
    let bad = gpio.pin(GPIO3).output()
    let slow = gpio.pin(GPIO10).input()
    var last: u32 = 0
    loop {
        let f = frames.pop().block()
        var s: u32 = f.seq
        var i: usize = 0
        while i < 4 {
            s = s +% f.words[i]
            i += 1
        }
        if s == f.sum && f.seq >= last {
            good.toggle()
        } else {
            bad.set(true)
        }
        last = f.seq
        if slow.is_high() {
            40.us().spin()
        }
    }
}

fn main() -> never {
    let pushed = gpio.pin(GPIO1).output()
    let dropped = gpio.pin(GPIO4).output()
    let slow = gpio.pin(GPIO11).input()
    var n: u32 = 0
    while n < FRAMES {
        let f = Frame { seq: n, words: [n, n *% 3, n +% 7, 0xA5A5_0000 | n], sum: n +% n +% n *% 3 +% (n +% 7) +% (0xA5A5_0000 | n) }
        if frames.try_push(f) {
            pushed.toggle()
        } else {
            dropped.toggle()
        }
        n += 1
        if slow.is_high() {
            40.us().spin()
        } else {
            4.us().spin()
        }
    }
    loop {}
}
