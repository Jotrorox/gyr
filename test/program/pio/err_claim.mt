// mote: check --target rp2040
// load() claims the pins it is given, like a #[claim] function
// (docs/program.md §14.1): a pin that a loaded program holds cannot be
// claimed again, by another program's load or anything else.
program p {
    out a: 1 pin
    loop { a = 1; a = 0 }
}

program q {
    out b: 1 pin
    loop { b = 1; wait 1; b = 0 }
}

fn main() -> never {
    let x = p.load(a = GPIO2).start()
    let y = q.load(b = GPIO2).start() // error@+0: GPIO2 already claimed by `x`
    loop {}
}
