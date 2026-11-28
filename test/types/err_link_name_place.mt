// mote: check
// #[link_name] names the C symbol an extern function is bound to
// (docs/cabi.md §4.1): Mote's own functions have no C symbol to rename.

// error@+1: #[link_name] belongs on an extern "C" function or block: it names the C symbol the function is bound to
#[link_name("helper")]
fn helper() -> u8 { 0 }

fn main() -> u8 { helper() }
