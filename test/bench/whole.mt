// mote: check --host macos-aarch64
// A program with no #[bench] fn is benched whole (docs/tools.md §2.9):
// main is its one bench, and what it prints is not shown. run.sh runs it.
use os.stdio

fn main() {
    var s: u64 = 1
    for i in 0..1000 { s = s *% 6364136223846793005 +% i as u64 }
    if s != 0 { stdio.out("benched whole\n") }
}
