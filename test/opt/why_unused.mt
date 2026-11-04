// mote: size --why unused
// A function no entry point reaches is not kept, so it is not in the
// program the backend sees (task 12's "absent from the .hex", before the
// backend exists).
fn unused() -> u8 { 7 }

fn main() -> never { loop {} }
