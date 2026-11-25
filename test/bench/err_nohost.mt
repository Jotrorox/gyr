// mote: bench
// Without --host or [target] host the program is built for the default
// part, the ATtiny85, which has no cycle counter to time with: #[bench] is
// refused at the attribute (docs/tools.md §2.9).
#[bench] // error@+0: #[bench] needs a host's cycle counter (docs/tools.md §2.9); on a part, mote timing and mote sim --profile count cycles
fn b() {}
