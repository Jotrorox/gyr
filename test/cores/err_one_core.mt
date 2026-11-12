// mote: check --target atmega328p
// A core block on a part with one core (docs/cores.md §1).

// error@+1: core 1 { … } needs a part with more than one core, and the atmega328p has one (CAPS.cores = 1)
core 1 {
    loop {}
}

fn main() -> never {
    loop {}
}
