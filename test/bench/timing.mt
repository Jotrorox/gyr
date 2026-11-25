// mote: check --host macos-aarch64
// Two benches under the host's cycle counter (docs/tools.md §2.9).
// run.sh runs them with mote bench and the fake counter (MOTE_BENCH_FAKE),
// so the rows are the same on every machine: the median and spread of
// each, a noisy one refused, --diff against the last run, --json.
fn work(n: u32) -> u32 {
    var s: u32 = 0
    for i in 0..n { s = s *% 31 +% i }
    s
}

#[bench]
fn short() {
    assert(work(1000) != 1)
}

#[bench]
fn long() {
    assert(work(100000) != 1)
}
