// mandel: the Mandelbrot set rendered by a pool of #[thread] workers
// (Phase 4 task 76, docs/threads.md §10). Ports Goose's
// samples/23_mandelbrot_threads.goose at commit 1838de45: main renders
// every row serially first, then queues one Job per row, a quit Job per
// worker, spawns thread.workers() workers (as many as the machine's
// CPUs, Goose's hardware_threads()), collects the finished Rows in
// whatever order they come and prints them in order, then whether they
// match the serial render; the two times go to stderr. Differences of
// representation: a Row's cells are a fixed [u8; 78] (Goose's inline
// u8[], W bytes either way: one flat value, copied once into the queue
// and once out); the rows land in a [u8; 2808] buffer of main's (Goose's
// growing byte buffer, appended to) at their own offset, so `order` is not
// needed; a row is built into an array, not pushed.
use fmt.sink
use os.clock
use os.stdio
use thread

const W: u32 = 78
const H: u32 = 36
const MAXITER: i64 = 20000 // BENCH_N

struct Job {
    y: i32,
}

struct Row {
    y: i32,
    cells: [u8; 78],
}

// Iterations until |z| > 2, or MAXITER.
fn iterate(cx: f64, cy: f64) -> i64 {
    let two: f64 = 2.0
    let four: f64 = 4.0
    var x: f64 = 0.0
    var y: f64 = 0.0
    var i: i64 = 0
    while i < MAXITER && x * x + y * y <= four {
        let nx = x * x - y * y + cx
        y = two * x * y + cy
        x = nx
        i += 1
    }
    i
}

fn render_row(y: u32, cells: &mut [u8; 78]) {
    let ramp: [u8; 10] = [32, 46, 58, 45, 61, 43, 42, 35, 37, 64] // " .:-=+*#%@"
    let fw = W as f64
    let fh = H as f64
    let x0: f64 = 2.2
    let y0: f64 = 1.2
    let dx: f64 = 3.0
    let dy: f64 = 2.4
    let zero: f64 = 0.0
    for x in 0..W {
        let cx = (zero - x0) + dx * (x as f64) / fw
        let cy = (zero - y0) + dy * (y as f64) / fh
        let n = iterate(cx, cy)
        cells[x] = if n == MAXITER { 64 } else { ramp[((n * 3) % 9) as usize] }
    }
}

// A worker: take a job, render it, send the row back; stop on y == -1.
#[thread] fn worker() {
    loop {
        let job = thread.qget<Job>()
        if job.y < 0 {
            break
        }
        var row = Row { y: job.y, cells: [0; 78] }
        render_row(job.y as u32, &mut row.cells)
        thread.qput(row)
    }
}

fn ms(ns: u64) -> u64 { ns / 1000000 }

fn main() {
    var out = stdio.stdout()
    var err = stdio.stderr()
    // Single-threaded first.
    let t0 = clock.monotonic_ns()
    var serial: [u8; 2808] = [0; 2808]
    var cells: [u8; 78] = [0; 78]
    for y in 0..H {
        render_row(y, &mut cells)
        for x in 0..W {
            serial[(y * W + x) as usize] = cells[x]
        }
    }
    let t1 = clock.monotonic_ns()

    // Then the pool: the jobs before the workers, a quit job per worker
    // after them, so every worker ends when the rows run out.
    var n = thread.workers()
    if n > 64 {
        n = 64
    }
    for y in 0..H {
        thread.qput(Job { y: y as i32 })
    }
    for _ in 0..n {
        thread.qput(Job { y: -1 })
    }
    var ids: [thread.Thread; ..64] = []
    for _ in 0..n {
        ids.push(thread.spawn(worker).unwrap())
    }
    var rows: [u8; 2808] = [0; 2808]
    for _ in 0..H {
        let row = thread.qget<Row>()
        let at = (row.y as u32) * W
        for x in 0..W {
            rows[(at + x) as usize] = row.cells[x]
        }
    }
    for t in ids {
        thread.join(t)
    }
    let t2 = clock.monotonic_ns()

    var same = true
    for y in 0..H {
        let a = (y * W) as usize
        stdio.out(&rows[a..a + 78])
        stdio.out("\n")
        for x in 0..78 {
            if rows[a + x] != serial[a + x] {
                same = false
            }
        }
    }
    let _ = sink.print(&mut out, "rows match the serial render: {}\n", same)
    let _ = sink.print(&mut err, "serial {} ms, {} threads {} ms\n", ms(t1 - t0), n, ms(t2 - t1))
}
