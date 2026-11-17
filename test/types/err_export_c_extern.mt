// mote: check
// An export and an extern "C" declaration of one name, in two modules
// (docs/export.md §1).
use cexport

// error@+1: 'c_version' is exported here and declared extern "C" at cexport/cexport.mt:9: C sees one symbol of that name
pub extern "C" fn c_version() -> u32 { 3 }

fn f() -> u32 { cexport.c_version() }
