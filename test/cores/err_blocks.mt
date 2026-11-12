// mote: check
// The core blocks against the part (docs/cores.md §1): the RP2040 has
// cores 0 and 1 (CAPS.cores = 2); core 0 runs what is outside every
// block; a core runs one block; its cores are numbered.

// error@+1: core 0 runs the program outside every core block (fn main); a core block names another core
core 0 {
    loop {}
}

core 1 {
    loop {}
}

// error@+1: core 1 has two blocks; a core runs one program, its block's statements
core 1 {
    loop {}
}

// error@+1: there is no core 2: the rp2040 has 2 cores (CAPS.cores), numbered 0 to 1
core 2 {
    loop {}
}

// error@+1: core lp: the rp2040's cores are numbered, 0 to 1 (CAPS.cores = 2)
core lp {
    loop {}
}

fn main() -> never {
    loop {}
}
