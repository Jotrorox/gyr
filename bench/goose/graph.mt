// graph: build the adjacency of V vertices and 8V random edges as CSR
// (compressed sparse rows) with a two-pass count-then-fill, then BFS from four
// sources, printing V + edges and the sum of the BFS distances. A port of
// Goose's bench/goose/graph_csr.goose at commit 1838de45 (the CSR row, the
// one Goose's summary headline uses for speed; graph.goose is its one-pass
// linked variant).
//
// Representation: Goose's `let ne = V * DEG` is the constant NE, so the
// arrays' counts are known. Goose's `dist` and `out` are global growing arrays; a
// growing array cannot be a static in Mote, so they are locals of main
// passed by reference to bfs. Goose's typed indices (`Vertex = u32 in dist`,
// `EdgeEnd = u32 upto out`) are plain u32 here, so Mote checks each index
// against its array's length where Goose proves it once (Goose's bfs is also
// `checkfree`). The BFS queue is a grow-shrink array `[u32; >..<]`, cleared
// per source, as Goose's `Vertex[>..<]`.
use os.stdio
use std.fmt

const V: u32 = 2000000 // BENCH_N
const DEG: u32 = 8
const SOURCES: u32 = 4
const NE: u32 = V * DEG

fn xs_next(x: u64) -> u64 {
    var v = x
    v ^= v << 13
    v ^= v >> 7
    v ^= v << 17
    v
}

fn xs_mod(x: u64, k: u64) -> i64 { (x % k) as i64 }

fn print_i64(v: i64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn bfs(src: u32, dist: &mut [i32; >..], out: &[u32; >..], start: &[u32; >..], q: &mut [u32; >..<]) -> i64 {
    assert(start.len() > dist.len())
    q.clear()
    dist[src] = 0
    q.push(src)
    var total: i64 = 0
    var qh: usize = 0
    while qh < q.len() {
        let u = q[qh]
        qh += 1
        let d = dist[u]
        total += d as i64
        for k in start[u]..start[u + 1] {
            let w = out[k]
            if dist[w] < 0 {
                dist[w] = d + 1
                q.push(w)
            }
        }
    }
    total
}

fn main() {
    var dist: [i32; >..] = []
    for v in 0..V { dist.push(-1) }
    var out: [u32; >..] = []
    for e in 0..NE { out.push(0) }
    var esrc: [i32; >..] = []
    var edst: [u32; >..] = []
    var start: [u32; >..] = []
    for v in 0..V + 1 { start.push(0) }
    var r: u64 = 12345
    for e in 0..NE {
        r = xs_next(r)
        let u = xs_mod(r, V as u64) as u32
        esrc.push(u as i32)
        edst.push(xs_mod(r >> 24, V as u64) as u32)
        start[u + 1] = start[u + 1] + 1
    }
    for v in 0..V { start[v + 1] = start[v + 1] + start[v] }
    var cursor: [u32; >..] = []
    for v in 0..V + 1 { cursor.push(start[v]) }
    for e in 0..NE {
        let s = esrc[e]
        out[cursor[s]] = edst[e]
        cursor[s] = cursor[s] + 1
    }
    var q: [u32; >..<] = []
    var total: i64 = 0
    var seed: u64 = 999
    for s in 0..SOURCES {
        seed = xs_next(seed)
        let src = xs_mod(seed, V as u64)
        for i in 0..dist.len() { dist[i] = -1 }
        total += bfs(src as u32, &mut dist, &out, &start, &mut q)
    }
    print_i64((V + NE) as i64)
    print_i64(total)
}
