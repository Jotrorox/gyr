// mote: check --std ../../../../std --target rp2350
// The strict package of test/accel (docs/accel.md §7): a digest it will
// only take from an engine.
use std.crypto.sha256

pub async fn tag(data: &[u8]) -> [u8; 32] { await sha256.hash(data) }
