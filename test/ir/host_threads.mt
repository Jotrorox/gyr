// mote: ir --verify --host linux-aarch64 --after reach
// Thread programs (docs/threads.md §2, §5, §6): the worker's program is
// linked into main's, its functions thread1.F, its own static (thread 1)
// in its block; main starts it with intrinsic thread_start.worker (k = 1)
// and frees its slot with thread_reap; hal.host.end in the thread program
// is thread_exit; the queues of u32 and u64 are shared statics both
// programs reach, put_begin/put_end and get_begin/get_end around the copy.
use hal.host
use thread

static var SEEN: u32 = 0

#[thread] fn worker() {
    let v = thread.qget<u32>()
    SEEN += v
    if v == 0 {
        host.end(0)
    }
    thread.qput(SEEN as u64)
}

fn main() -> u8 {
    let t = thread.spawn(worker).unwrap()
    thread.qput(1 as u32)
    let r = thread.qget<u64>()
    thread.join(t)
    r as u8
}
