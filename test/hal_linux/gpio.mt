// mote: check --host linux-aarch64
// hal.linux.gpio on gpio-sim's chip (docs/hal_linux.md §6): run.sh's VM
// half makes a bank of eight lines in configfs, runs this with the chip's
// path, and answers each line it prints on stdout with a line on stdin
// once it has checked the simulated line through sysfs. Line 0 is driven
// low, high and toggled (sim_gpio0/value must follow); line 1 is an input
// with a pull-down, then the script writes sim_gpio1/pull, and the edges
// it makes are awaited (an io_uring read of the line's event, or epoll's
// readiness when built with --wake epoll) and the level read back.
use exec.full
use fmt.sink
use hal.linux.gpio
use hal.timer
use hal.traits.{InputPin, OutputPin}
use os.env
use os.stdio

// The script's answer: one line on stdin.
fn ack() {
    var b: [u8; 1] = [0]
    loop {
        match stdio.read_in(&mut b) {
            Ok(n) => if n == 0 || b[0] == 10 { return },
            Err(_) => return,
        }
    }
}

fn say(s: &[u8]) {
    stdio.out(s)
    stdio.out("\n")
}

// Through hal.traits, as a driver written for any part would.
fn drive<P: OutputPin>(p: &P) { p.set_high() }

fn level<P: InputPin>(p: &P) -> bool { p.is_high() }

// Tells the script, once the edge wait has started, to move the line.
async fn announce(rising: bool) {
    await timer.after(20.ms())
    if rising {
        say("line 1: waiting for a rising edge")
    } else {
        say("line 1: waiting for a falling edge")
    }
}

async fn main() {
    var out = stdio.stdout()
    var path: [u8; 64] = [0; 64]
    let n = match env.arg(1, &mut path) {
        Some(k) => k,
        None => return,
    }
    let chip = &path[0..n]
    var name: [u8; 32] = [0; 32]
    match gpio.lines(chip, &mut name) {
        Ok(k) => { let _ = sink.print(&mut out, "chip: {} lines\n", k) }
        Err(e) => {
            let _ = sink.print(&mut out, "chip: errno {}\n", e.code)
            return
        }
    }
    let led = match gpio.output(chip, 0, false) {
        Ok(o) => o,
        Err(e) => {
            let _ = sink.print(&mut out, "output: errno {}\n", e.code)
            return
        }
    }
    say("line 0: low")
    ack()
    drive(&led)
    say("line 0: high")
    ack()
    led.toggle()
    say("line 0: low")
    ack()
    gpio.release(led)
    let btn = match gpio.input(chip, 1, gpio.Pull.Down) {
        Ok(i) => i,
        Err(e) => {
            let _ = sink.print(&mut out, "input: errno {}\n", e.code)
            return
        }
    }
    let _ = sink.print(&mut out, "line 1: input, high {}\n", level(&btn))
    ack()
    let a = spawn announce(true)
    match await btn.edge(gpio.Edge.Rising) {
        Ok(e) => { let _ = sink.print(&mut out, "line 1: rising edge {}, high {}\n", e.rising, btn.is_high()) }
        Err(e) => { let _ = sink.print(&mut out, "edge: errno {}\n", e.code) }
    }
    let _ = await a.unwrap()
    ack()
    let f = spawn announce(false)
    match await btn.edge(gpio.Edge.Falling) {
        Ok(e) => { let _ = sink.print(&mut out, "line 1: falling edge {}, high {}\n", !e.rising, btn.is_high()) }
        Err(e) => { let _ = sink.print(&mut out, "edge: errno {}\n", e.code) }
    }
    let _ = await f.unwrap()
    gpio.close(btn)
    say("done")
}
