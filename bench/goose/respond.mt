// respond: build and render N JSON responses, each a user name and a list
// of line items with a total, and checksum the bytes with FNV-1a. Ports
// Goose's respond_stream.goose (the streaming row: each response written
// straight into its output buffer as it is generated, no response object
// in between) at commit 1838de45.
//
// Each response is a growing byte array local to handle, released when
// it returns, as in Goose. Goose's out.append("...") is std.str's
// push_bytes; its fixed-capacity u8[..24] digit buffer is a [u8; ..24].
use os.stdio
use std.fmt
use std.str

const N: u32 = 1600000 // BENCH_N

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

fn print_u64(v: u64) {
    var b: [u8; 32] = [0; 32]
    let n = fmt.write(&mut b, "{}\n", v).unwrap()
    stdio.out(&b[0..n])
}

fn emit_int(out: &mut [u8; >..], v: i64) {
    if v == 0 {
        out.push(b'0')
        return
    }
    var d = v
    var tmp: [u8; ..24] = []
    while d > 0 {
        tmp.push(b'0' + (d % 10) as u8)
        d /= 10
    }
    var i = tmp.len()
    while i > 0 {
        i -= 1
        out.push(tmp[i])
    }
}

fn emit_name(out: &mut [u8; >..], seed: u64) {
    var r = xs_next(seed)
    let n = 3 + xs_mod(r, 8)
    let odd = xs_mod(r >> 8, 8) == 0
    out.push(b'"')
    for i in 0..n {
        r = xs_next(r)
        if odd && i == 1 {
            out.push(b'\\')
            out.push(if xs_mod(r, 2) == 0 { b'"' } else { b'\\' })
        } else {
            out.push(b'a' + xs_mod(r, 26) as u8)
        }
    }
    out.push(b'"')
}

fn emit_sku(out: &mut [u8; >..], seed: u64) {
    var r = xs_next(seed)
    out.push(b'"')
    out.push(b'A' + xs_mod(r, 26) as u8)
    out.push(b'A' + xs_mod(r >> 8, 26) as u8)
    for i in 0..4 {
        r = xs_next(r)
        out.push(b'0' + xs_mod(r, 10) as u8)
    }
    out.push(b'"')
}

// FNV-1a, the checksum every row of the benchmark computes.
fn fnv(s: &[u8]) -> u64 {
    var h: u64 = 14695981039346656037
    for b in s { h = (h ^ b as u64) *% 1099511628211 }
    h
}

fn handle(seed: u64) -> (u64, i64) {
    let r0 = xs_next(seed)
    let n = 1 + xs_mod(r0, 8)
    var out: [u8; >..] = []
    str.push_bytes(&mut out, b"{\"id\":")
    emit_int(&mut out, xs_mod(r0 >> 4, 1000000))
    str.push_bytes(&mut out, b",\"user\":")
    emit_name(&mut out, r0 >> 8)
    str.push_bytes(&mut out, b",\"items\":[")
    var total: i64 = 0
    var r = r0 >> 16
    for i in 0..n {
        r = xs_next(r)
        if i > 0 { out.push(b',') }
        let qty = 1 + xs_mod(r >> 8, 5)
        let price = 100 + xs_mod(r >> 16, 99900)
        str.push_bytes(&mut out, b"{\"sku\":")
        emit_sku(&mut out, r)
        str.push_bytes(&mut out, b",\"qty\":")
        emit_int(&mut out, qty)
        str.push_bytes(&mut out, b",\"price\":")
        emit_int(&mut out, price)
        out.push(b'}')
        total += qty * price
    }
    str.push_bytes(&mut out, b"],\"total\":")
    emit_int(&mut out, total)
    out.push(b'}')
    (fnv(&out), out.len() as i64)
}

fn main() {
    var seed: u64 = 12345
    var h: u64 = 0
    var bytes: i64 = 0
    for i in 0..N {
        seed = xs_next(seed)
        let (hh, l) = handle(seed)
        h = h ^ (hh *% 31 +% i as u64)
        bytes += l
    }
    print_i64(N as i64)
    print_i64(bytes)
    print_u64(h)
}
