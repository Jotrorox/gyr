// mote: check --target rp2040
// A program runs on one state machine, so it is loaded at one place in
// the program (docs/program.md §12.4).
program p {
    out a: 1 pin
    loop { a = 1; a = 0 }
}

fn first() {
    let x = p.load(a = GPIO2).start()
}

fn main() -> never {
    first()
    let y = p.load(a = GPIO3).start() // error@+0: program 'p' is loaded twice: it runs on one state machine (declare a second program with the same body to run it twice)
    loop {}
}
