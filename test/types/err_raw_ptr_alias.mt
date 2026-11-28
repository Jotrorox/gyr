// mote: check
// An alias of a raw pointer used outside C's places is refused at the use,
// naming the alias (docs/cabi.md §2).
pub struct Handle_T c {}
pub type Handle = *mut Handle_T
fn keep(h: Handle) {} // error@+0: a raw pointer (*mut Handle_T, the type alias 'Handle') is C's: it is written in an extern "C" or #[c_callback] signature and in a c-layout struct, nowhere else
fn main() {}
