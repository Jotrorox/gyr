// mote: check
// A program's handle is Loaded or Running (docs/program.md §4).
program idle {
    out led: 1 pin
    loop {
        led = 1
        wait 1
    }
}

struct Started {}

struct Holder {
    p: Program<idle, Running>,
}

fn started(h: &Holder) -> Program<idle, Started> { // error@+0: a program's handle is Loaded or Running
    loop {}
}
