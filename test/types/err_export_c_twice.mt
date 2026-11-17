// mote: check
// Two exports of one name, in two modules: C sees one symbol
// (docs/export.md §1).
use cexport

// error@+1: two exported functions are named 'mote_sum': C sees one symbol of that name
pub extern "C" fn mote_sum(a: u32, b: u32) -> u32 {
    a + b
}

fn f() -> u32 { cexport.mote_sum(1, 2) }
