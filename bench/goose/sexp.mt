// sexp: generate N s-expression forms as text, parse the text into a tree in
// one grow-only pool, then walk the tree four times. Prints the text's length,
// the node count, the form count, the error's length (0) and the walks' sum.
// A port of Goose's bench/goose/sexp.goose at commit 1838de45.
//
// As in Goose, children are linked first-child / previous-sibling, so every
// node is complete when it is pushed and no link is patched afterwards, and
// the walk sees each list's children in reverse source order; the links are
// self-relative offsets into the pool, null for the end of a chain; symbol
// text is copied into its node; the parser has a `return ... from` error path
// it never takes on this input; the walk recurses along the sibling chain.
//
// Representation differences, each forced by a gap in Mote today:
// - Goose's nodes are a variable-mode enum `Sexp..` in a sequential pool, each
//   node exactly its variant's size, the symbol inline behind a varint length
//   (`u8[varint]`) and the number a varint. In Mote a variable-mode payload
//   cannot hold a varint or variable-length bytes, push onto a sequential
//   array gives no reference to the element it wrote (the next node links to
//   it), and a fixed-mode enum's payload cannot hold a relative link that
//   `match` reads. So a node is one struct of 24 bytes in a `[Node; >..]`:
//   a kind byte, both links, the number as an i32 (the generator's numbers are
//   below 100000), and the symbol inline in a capped `[u8; ..14]` (the
//   generator's symbols have 3 to 14 letters; a longer one is a parse error).
// - Goose's links are `Sexp..&<u32>?`; Mote's relative links are at most
//   16 bits, `?&<u16> Node`: a link stays inside one form (at most 781 nodes,
//   18.7 KB), so it fits, and a store that did not would trap. A link is set by
//   assignment after the push (a literal takes None for a link, docs/bytes.md
//   §5: its displacement depends on where the field is).
// - Goose's text, pos, pool and roots are globals; growing arrays cannot be
//   statics, so text, pool and roots are locals of main passed by reference,
//   and pos is a static. Roots are references into the pool, as in Goose.
// - Goose's parse_all returns (count, message); here a Result whose error is
//   an enum (a `return ... from` cannot carry a reference), and the printed
//   error length is the message's length, 0 on success.
use os.stdio
use std.fmt
use std.str

const N: u32 = 300000 // BENCH_N
const DEPTH: i64 = 4
const PASSES: i64 = 4
const MAXSYM: u32 = 14
const NROOTS: usize = N as usize

const SYM: u8 = 0
const NUM: u8 = 1
const LIST: u8 = 2

struct Node {
    v: i32,
    first: ?&<u16> Node,
    next: ?&<u16> Node,
    kind: u8,
    name: [u8; ..MAXSYM],
}

enum PErr { Eof, Unclosed, Long }

static var pos: usize = 0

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

// --- generation -----------------------------------------------------------------

fn emit_sym(text: &mut [u8; >..], seed: u64) {
    var r = seed
    let n = 3 + xs_mod(r, 12)
    for i in 0..n {
        r = xs_next(r)
        text.push((97 + xs_mod(r, 26)) as u8)
    }
}

#[recursive(max_depth = 5)]
fn gen(text: &mut [u8; >..], depth: i64, seed: u64) -> u64 {
    var r = xs_next(seed)
    if depth == 0 || xs_mod(r, 4) == 0 {
        if xs_mod(r >> 8, 2) == 0 {
            emit_sym(text, r)
        } else {
            str.push_u32(text, xs_mod(r >> 16, 100000) as u32)
        }
        text.push(32)
        return r
    }
    text.push(40)
    let kids = 2 + xs_mod(r >> 24, 4)
    for k in 0..kids { r = gen(text, depth - 1, r) }
    text.push(41)
    text.push(32)
    r
}

// --- parsing --------------------------------------------------------------------

fn skip_space(text: &[u8; >..]) {
    while pos < text.len() && text[pos] == 32 { pos += 1 }
}

// The node just pushed, its links set in place.
fn linked(pool: &mut [Node; >..], first: ?&Node, prev: ?&Node) -> &Node {
    let n = &mut pool[pool.len() - 1]
    n.first = first
    n.next = prev
    n
}

#[recursive(max_depth = 6)]
fn parse_node(pool: &mut [Node; >..], text: &[u8; >..], prev: ?&Node) -> &Node {
    skip_space(text)
    if pos >= text.len() { return PErr.Eof from parse_all }
    let c = text[pos]
    if c == 40 {
        pos += 1
        var chain: ?&Node = None
        loop {
            skip_space(text)
            if pos >= text.len() { return PErr.Unclosed from parse_all }
            if text[pos] == 41 {
                pos += 1
                break
            }
            chain = Some(parse_node(pool, text, chain))
        }
        pool.push(Node { v: 0, first: None, next: None, kind: LIST, name: [] })
        return linked(pool, chain, prev)
    }
    let start = pos
    if c >= 48 && c <= 57 {
        var v: i32 = 0
        while pos < text.len() && text[pos] >= 48 && text[pos] <= 57 {
            v = v * 10 + (text[pos] - 48) as i32
            pos += 1
        }
        pool.push(Node { v: v, first: None, next: None, kind: NUM, name: [] })
        return linked(pool, None, prev)
    }
    while pos < text.len() && text[pos] != 32 && text[pos] != 40 && text[pos] != 41 { pos += 1 }
    if pos - start > MAXSYM as usize { return PErr.Long from parse_all }
    // The symbol's bytes, copied straight into the node.
    pool.push(Node { v: 0, first: None, next: None, kind: SYM, name: [] })
    let n = &mut pool[pool.len() - 1]
    for i in start..pos { n.name.push(text[i]).unwrap() }
    linked(pool, None, prev)
}

fn parse_all(pool: &mut [Node; >..], text: &[u8; >..], roots: &mut [&Node; >..]) -> Result<i64, PErr> {
    loop {
        skip_space(text)
        if pos >= text.len() { break }
        let r = parse_node(pool, text, None)
        roots.push(r)
    }
    Ok(roots.len() as i64)
}

// --- walking --------------------------------------------------------------------

// The pass index rides along so the four walks are four different
// computations (Goose's bench/notes.md).
#[recursive(max_depth = 8)]
fn walk(n: &Node, p: i64) -> i64 {
    if n.kind == SYM { return n.name.len() as i64 + n.name[0] as i64 + p }
    if n.kind == NUM { return n.v as i64 ^ p }
    1 + walk_chain(n.first, p)
}

#[recursive(max_depth = 32)]
fn walk_chain(c: ?&Node, p: i64) -> i64 {
    match c {
        Some(n) => walk(n, p) + walk_chain(n.next, p),
        None => 0,
    }
}

fn main() {
    var text: [u8; >..] = []
    var seed: u64 = 12345
    for i in 0..N { seed = gen(&mut text, DEPTH, seed) }
    var pool: [Node; >..] = []
    var roots: [&Node; >..] = [] max = NROOTS
    var nroots: i64 = 0
    var errlen: i64 = 0
    match parse_all(&mut pool, &text, &mut roots) {
        Ok(k) => { nroots = k }
        Err(e) => {
            errlen = match e {
                PErr.Eof => 3,
                PErr.Unclosed => 8,
                PErr.Long => 4,
            }
        }
    }
    print_i64(text.len() as i64)
    print_i64(pool.len() as i64)
    print_i64(nroots)
    print_i64(errlen)
    var total: i64 = 0
    for p in 0..PASSES {
        for r in roots { total += walk(r, p) }
    }
    print_i64(total)
}
