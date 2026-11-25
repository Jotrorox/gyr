// mote: test --host linux-x86_64
// mote test on a host builds an AArch64 test image (docs/tools.md §2.8):
// the x86-64 backend makes none yet (Phase 4 task 69), so it is refused.
// The AArch64 hosts' runs are test/testing/host/run.sh's.
#[test]
fn t() {}
