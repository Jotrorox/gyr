// mote: check
// What a header declares (docs/export.md §4), built by test/export/run.sh
// with --lib: a c struct by value inside another, an array field, a struct
// that reaches itself through a pointer (forward typedefs), a parameter
// named as a C keyword, a mutable slice, bool and isize; and a C function
// the library calls, which stays undefined in the object (the project's).
struct Point c {
    x: i16,
    y: i16,
}

struct Box c {
    min: Point,
    max: Point,
    tag: [u8; 3],
    big: u64,
}

struct Node c {
    next: ?&Node,
    value: u32,
}

extern "C" {
    fn host_log(value: u32)
}

pub extern "C" fn mote_area(b: &Box) -> u32 {
    let w = (b.max.x - b.min.x) as u32
    let h = (b.max.y - b.min.y) as u32
    host_log(w)
    w * h
}

pub extern "C" fn mote_sum_list(n: ?&Node) -> u32 {
    match n {
        Some(p) => p.value,
        None => 0,
    }
}

pub extern "C" fn mote_fill(out: &mut [u8], char: u8) -> bool {
    for i in 0..out.len() {
        out[i] = char
    }
    out.len() > 0
}

pub extern "C" fn mote_grow(b: Box, by: isize) -> Box { b }
