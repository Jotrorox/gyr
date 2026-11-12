// mote: check
// Program<P, …> names a program; a struct is no program (docs/program.md §4).
struct Plain {
    x: u8,
}

struct Holder {
    p: Program<Plain, Running>, // error@+0: 'Plain' is not a program
}
