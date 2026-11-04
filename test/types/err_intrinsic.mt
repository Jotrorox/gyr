// mote: check
// #[intrinsic] marks the standard library's built-ins (docs/exec.md §2);
// a program cannot declare one.
// error@+1: #[intrinsic] is for the standard library's built-ins; fn cli is not in it
#[intrinsic] fn cli()

fn main() {}
