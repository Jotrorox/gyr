// mote: check --host macos-aarch64
// fmt.sink.print to the standard output and fmt.write into a buffer on a
// host (docs/fmt.md §11.5), with every conversion, floats among them:
// run natively by test/fmt/ryu/run.sh, its output against print.out.
use fmt
use fmt.float
use fmt.sink
use os.stdio

// A sink of our own: it counts, and fails past a limit.
struct Tally {
    n: usize,
    calls: usize,
    limit: usize,
}

fn write(t: &mut Tally, data: &[u8]) -> bool {
    if t.n + data.len() > t.limit { return false }
    t.n += data.len()
    t.calls += 1
    true
}

// 10^k as an f64, and 2^-k as an f32 (the lexer has no exponents yet)
fn ten(k: u32) -> f64 {
    var x: f64 = 1.0
    for _ in 0..k { x = x * 10.0 }
    x
}

fn half(k: u32) -> f32 {
    var x: f32 = 1.0
    for _ in 0..k { x = x * 0.5 }
    x
}

fn main() {
    var out = stdio.stdout()
    let tenth: f32 = 0.1
    let one: f64 = 1.0
    let three: f64 = 3.0
    let third = one / three
    let big: f64 = ten(300) * ten(10)
    let tiny: f32 = half(149)
    let _ = sink.print(&mut out, "u8 {} i16 {} u32 {} i64 {}\n", 255 as u8, -300 as i16, 4000000000 as u32,
        -9223372036854775807 as i64)
    let _ = sink.print(&mut out, "bool {} {} str {} braces {{}}\n", true, false, "text")
    let p24: f32 = 16777216.0
    let _ = sink.print(&mut out, "f32 {} {} {} {}\n", tenth, tenth * 3.0, tiny, p24)
    let int17: f64 = 123456789012345680.0
    let _ = sink.print(&mut out, "f64 {} {} {} {}\n", third, big, -big, int17)
    let zero: f64 = 0.0
    let small_f: f64 = 0.0001
    let _ = sink.print(&mut out, "f64 {} {} {} {}\n", zero, -zero, zero / zero, small_f)
    let tq: q<8, 8> = 21.5
    let _ = sink.print(&mut out, "q {} usize {}\n", tq, 12345 as usize)

    // a text longer than CHUNK goes in pieces
    var t = Tally { n: 0, calls: 0, limit: 100000 }
    let long: [u8; 300] = [120; 300]
    match sink.print(&mut t, "[{}] {}", long, third) {
        Ok(n) => {
            let _ = sink.print(&mut out, "tally {} bytes in {} writes, print says {}\n", t.n, t.calls, n)
        }
        Err(_) => stdio.out("tally failed\n"),
    }
    var b = Tally { n: 0, calls: 0, limit: 500 }
    match sink.print(&mut b, "{} {} {}", long, long, long) {
        Ok(_) => stdio.out("broken: no error?\n"),
        Err(n) => { let _ = sink.print(&mut out, "broken after {} bytes\n", n) }
    }

    // fmt.write into a buffer, the same conversions
    var line: [u8; 40] = [0; 40]
    let quarter_micro: f64 = 0.00000025
    match fmt.write(&mut line, "{} {} {}", tenth, third, quarter_micro) {
        Ok(n) => {
            stdio.out(&line[0..n])
            stdio.out("\n")
        }
        Err(f) => { let _ = sink.print(&mut out, "full: {}\n", f.needed) }
    }
    var small: [u8; 8] = [0; 8]
    match fmt.write(&mut small, "{}", third) {
        Ok(_) => stdio.out("small: fits?\n"),
        Err(f) => { let _ = sink.print(&mut out, "small: needs {}, kept {}\n", f.needed, &small) }
    }
}
