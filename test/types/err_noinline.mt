// mote: check
// #[noinline] is a function's attribute (docs/passes.md §9).

#[noinline] // error@+0: #[noinline] belongs on a fn
struct S { a: u8 }

fn main() {}
