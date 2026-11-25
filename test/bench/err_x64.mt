// mote: bench --host linux-x86_64
// The x86-64 backend makes no bench image yet (rdtsc comes with its test
// images, Phase 4 task 69): refused as mote test refuses it.
#[bench]
fn b() {}
