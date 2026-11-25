// calc: many small parses with real error paths. N arithmetic expressions
// are generated, parsed by recursive descent into an AST and evaluated; a
// quarter of them are damaged first (a paren dropped, a stray character, a
// truncated text, a division by zero), so the error path is taken from
// deep inside the recursion. Ports Goose's calc.goose at commit 1838de45.
//
// As in Goose, each input's AST is a growing array local to run_one,
// released by its return however the input ends, the parse cursor is a
// static, and an error leaves the recursion by `return ... from run_one`.
//
// Representation: Goose's AST is a sequential array of the variable-mode
// Expr.. with 2-byte relative links (Expr..&<u16>) and a varint number.
// Mote's variable mode holds bytes, not links, in a payload, and a
// sequential array is iterated, not indexed (docs/enums.md §2, §3), so a
// tree cannot be walked in it; the AST is a growing array of the fixed
// mode, [Expr; >..], linked by u16 indices (8 bytes a node), and the number
// is a u32 (every number the generator writes is at most two digits).
// A push gives no reference in Mote, so a node's index is the array's
// length before the push. Goose's static text, a growing array, cannot be
// a static in Mote: it is a local of main passed down by reference.
// Goose's text.resize(len / 2) is a run of pops (a grow-shrink array has
// pop and clear), and its overloads of eval per variant are one match.
use os.stdio
use std.fmt

const N: u32 = 1600000 // BENCH_N

const E_EOF: i64 = 1
const E_PAREN: i64 = 2
const E_TOKEN: i64 = 3
const E_DIV0: i64 = 4

enum Expr {
    Num { v: u32 },
    Neg { of: u16 },
    Paren { of: u16 },
    Bin { op: u8, l: u16, r: u16 },
}

static var POS: usize = 0
static var NODES: i64 = 0 // Every node ever built, bad inputs included.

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

// --- generation --------------------------------------------------------------

fn emit_num(text: &mut [u8; >..<], v: i64) {
    if v >= 10 { text.push(b'0' + (v / 10) as u8) }
    text.push(b'0' + (v % 10) as u8)
}

#[recursive(max_depth = 16)]
fn gen(text: &mut [u8; >..<], depth: i64, seed: u64) -> u64 {
    var r = xs_next(seed)
    let k = xs_mod(r, 8)
    if depth == 0 || k == 0 {
        emit_num(text, 1 + xs_mod(r >> 8, 99))
        return r
    }
    if k == 1 {
        text.push(b'-')
        return gen(text, depth - 1, r)
    }
    if k == 2 {
        text.push(b'(')
        r = gen(text, depth - 1, r)
        text.push(b')')
        return r
    }
    r = gen(text, depth - 1, r)
    let op = xs_mod(r >> 16, 4)
    text.push(b' ')
    if op == 0 {
        text.push(b'+')
    } else if op == 1 {
        text.push(b'-')
    } else if op == 2 {
        text.push(b'*')
    } else {
        text.push(b'/')
    }
    text.push(b' ')
    gen(text, depth - 1, xs_next(r))
}

// One in four inputs is damaged after generation.
fn corrupt(text: &mut [u8; >..<], seed: u64) {
    let kind = xs_mod(seed, 16)
    if kind == 0 {
        var i = text.len()
        while i > 0 {
            i -= 1
            if text[i] == b')' {
                text[i] = b' '
                return
            }
        }
        text[0] = b'#'
        return
    }
    if kind == 1 {
        text[xs_mod(seed >> 8, text.len() as u64) as usize] = b'#'
        return
    }
    if kind == 2 {
        let half = text.len() / 2
        while text.len() > half { text.pop() }
        return
    }
    if kind == 3 {
        for c in b" / 0" { text.push(c) }
    }
}

// --- parsing -----------------------------------------------------------------

fn skip(text: &[u8; >..<]) {
    while POS < text.len() && text[POS] == b' ' { POS += 1 }
}

// The index the next push gives a node.
fn next(pool: &[Expr; >..]) -> u16 { pool.len() as u16 }

#[recursive(max_depth = 64)]
fn parse_expr(pool: &mut [Expr; >..], text: &[u8; >..<]) -> u16 {
    var lhs = parse_term(pool, text)
    loop {
        skip(text)
        if !(POS < text.len() && (text[POS] == b'+' || text[POS] == b'-')) { break }
        let op = text[POS]
        POS += 1
        let rhs = parse_term(pool, text)
        NODES += 1
        let at = next(pool)
        pool.push(Expr.Bin { op: op, l: lhs, r: rhs })
        lhs = at
    }
    lhs
}

#[recursive(max_depth = 64)]
fn parse_term(pool: &mut [Expr; >..], text: &[u8; >..<]) -> u16 {
    var lhs = parse_factor(pool, text)
    loop {
        skip(text)
        if !(POS < text.len() && (text[POS] == b'*' || text[POS] == b'/')) { break }
        let op = text[POS]
        POS += 1
        let rhs = parse_factor(pool, text)
        NODES += 1
        let at = next(pool)
        pool.push(Expr.Bin { op: op, l: lhs, r: rhs })
        lhs = at
    }
    lhs
}

#[recursive(max_depth = 64)]
fn parse_factor(pool: &mut [Expr; >..], text: &[u8; >..<]) -> u16 {
    skip(text)
    if !(POS < text.len()) { return (0, E_EOF) from run_one }
    let c = text[POS]
    if c >= b'0' && c <= b'9' {
        var v: i64 = 0
        while POS < text.len() && text[POS] >= b'0' && text[POS] <= b'9' {
            v = v * 10 + (text[POS] - b'0') as i64
            POS += 1
        }
        NODES += 1
        let at = next(pool)
        pool.push(Expr.Num { v: v as u32 })
        return at
    }
    if c == b'-' {
        POS += 1
        let f = parse_factor(pool, text)
        NODES += 1
        let at = next(pool)
        pool.push(Expr.Neg { of: f })
        return at
    }
    if c != b'(' { return (0, E_TOKEN) from run_one }
    POS += 1
    let e = parse_expr(pool, text)
    skip(text)
    if !(POS < text.len() && text[POS] == b')') { return (0, E_PAREN) from run_one }
    POS += 1
    NODES += 1
    let at = next(pool)
    pool.push(Expr.Paren { of: e })
    at
}

// --- evaluation --------------------------------------------------------------
// Unsigned, so overflow wraps identically in every language.

#[recursive(max_depth = 64)]
fn eval(pool: &[Expr; >..], e: u16) -> u64 {
    match pool[e] {
        Expr.Num { v } => v as u64,
        Expr.Neg { of } => 0 -% eval(pool, of),
        Expr.Paren { of } => eval(pool, of),
        Expr.Bin { op, l, r } => {
            let a = eval(pool, l)
            let b = eval(pool, r)
            if op == b'+' { return a +% b }
            if op == b'-' { return a -% b }
            if op == b'*' { return a *% b }
            if b == 0 { return (0, E_DIV0) from run_one }
            a / b
        }
    }
}

// One input: its own AST pool, released on return however the input ends.
fn run_one(text: &[u8; >..<]) -> (u64, i64) {
    var pool: [Expr; >..] = []
    POS = 0
    let root = parse_expr(&mut pool, text)
    skip(text)
    if POS != text.len() { return (0, E_TOKEN) }
    (eval(&pool, root), 0)
}

fn main() {
    var text: [u8; >..<] = []
    var seed: u64 = 12345
    var ok: i64 = 0
    var errs: [i64; 5] = [0; 5]
    var sum: u64 = 0
    var chars: i64 = 0
    for i in 0..N {
        seed = xs_next(seed)
        text.clear()
        let depth = 3 + xs_mod(seed, 4)
        let s = gen(&mut text, depth, seed >> 8)
        corrupt(&mut text, s)
        chars += text.len() as i64
        let (v, err) = run_one(&text)
        if err == 0 {
            ok += 1
            sum = sum *% 31 +% v
        } else {
            errs[err as usize] += 1
        }
    }
    print_i64(chars)
    print_i64(NODES)
    print_i64(ok)
    print_i64(errs[E_EOF as usize])
    print_i64(errs[E_PAREN as usize])
    print_i64(errs[E_TOKEN as usize])
    print_i64(errs[E_DIV0 as usize])
    print_u64(sum)
}
