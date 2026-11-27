// mote: check --host linux-aarch64
// A program that never ends (docs/prof.md §1, §3): mote prof --until stops
// it with SIGTERM, which a profiling image takes as the end of the run:
// its samples are written and the table is printed. test/prof/run.sh
// profiles it so.
static var STATE: u64 = 1

fn mix(x: u64) -> u64 {
    var y = x
    for _ in 0..1000 {
        y = y *% 6364136223846793005 +% 1442695040888963407
    }
    y
}

fn main() -> u8 {
    loop {
        STATE = mix(STATE)
    }
}
