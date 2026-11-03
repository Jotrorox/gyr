// mote: check
// usize is the target's address width, spelled out.
fn mid(xs: &[u8]) -> usize { xs.len / 2 }
fn at(xs: &[u8], i: u8, j: usize) -> u8 { xs[i] +% xs[j] }
