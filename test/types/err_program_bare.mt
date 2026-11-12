// mote: check
// Program names a handle with its program and state (docs/program.md §4).
struct Holder {
    p: Program, // error@+0: 'Program' needs a program and its state, as in Program<P, Running>
}
