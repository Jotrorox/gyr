// mote: prof --host windows-x86_64 --samples win_threads.samples
// Threads in a profile (docs/prof.md §4 rule 6): two workers of one
// thread fn each sum a range, main waits for both results. The samples
// file puts samples on main's thread and on two others, whose places are
// in the worker's program (its threadK. functions), so each is named
// after the thread fn and numbered as it first appears. test/prof/run.sh
// also profiles it on the Windows machine. On Windows the samples are the
// timer thread's (docs/windows.md §4.7): EVENT 5, threads by their ids.
use thread

struct Job {
    lo: u64,
    hi: u64,
}

#[thread] fn worker() {
    let job = thread.qget<Job>()
    var s: u64 = 0
    var i = job.lo
    while i < job.hi {
        s +%= i *% i
        i += 1
    }
    thread.qput(s)
}

fn main() -> u8 {
    let a = thread.spawn(worker).unwrap()
    let b = thread.spawn(worker).unwrap()
    thread.qput(Job { lo: 0, hi: 200_000_000 })
    thread.qput(Job { lo: 200_000_000, hi: 400_000_000 })
    let s = thread.qget<u64>() +% thread.qget<u64>()
    thread.join(a)
    thread.join(b)
    if s == 0 { 1 } else { 0 }
}
