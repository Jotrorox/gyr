// mote: check
// An exported function is a Mote function too (docs/export.md §1): another
// module calls it by its module's name, with Mote's arguments.
use cexport

fn twice(x: u32) -> u32 { cexport.mote_sum(x, x) }
