// mote: size --why tail
// pass inline (docs/passes.md §9): a function called once is copied into
// its caller unless both are larger than OPT_INLINE_ONCE_BIG (300). `head`
// is called once, from main, which is small: it is copied into main.
// `tail` is called once, from head, and both are large: once head is in
// main, main is large too, and tail stays a function of its own (no line
// here says pass inline copied it).
static var acc: [u32; 4] = [1, 2, 3, 4]

fn tail(x: u32) -> u32 {
    var a = x
    a = a *% 3 +% acc[0]
    acc[1] = a ^ 1
    a = a *% 4 +% acc[1]
    acc[2] = a ^ 2
    a = a *% 5 +% acc[2]
    acc[3] = a ^ 3
    a = a *% 6 +% acc[3]
    acc[0] = a ^ 4
    a = a *% 7 +% acc[0]
    acc[1] = a ^ 5
    a = a *% 3 +% acc[1]
    acc[2] = a ^ 6
    a = a *% 4 +% acc[2]
    acc[3] = a ^ 7
    a = a *% 5 +% acc[3]
    acc[0] = a ^ 8
    a = a *% 6 +% acc[0]
    acc[1] = a ^ 9
    a = a *% 7 +% acc[1]
    acc[2] = a ^ 10
    a = a *% 3 +% acc[2]
    acc[3] = a ^ 11
    a = a *% 4 +% acc[3]
    acc[0] = a ^ 12
    a = a *% 5 +% acc[0]
    acc[1] = a ^ 13
    a = a *% 6 +% acc[1]
    acc[2] = a ^ 14
    a = a *% 7 +% acc[2]
    acc[3] = a ^ 15
    a = a *% 3 +% acc[3]
    acc[0] = a ^ 16
    a = a *% 4 +% acc[0]
    acc[1] = a ^ 17
    a = a *% 5 +% acc[1]
    acc[2] = a ^ 18
    a = a *% 6 +% acc[2]
    acc[3] = a ^ 19
    a = a *% 7 +% acc[3]
    acc[0] = a ^ 20
    a = a *% 3 +% acc[0]
    acc[1] = a ^ 21
    a = a *% 4 +% acc[1]
    acc[2] = a ^ 22
    a = a *% 5 +% acc[2]
    acc[3] = a ^ 23
    a = a *% 6 +% acc[3]
    acc[0] = a ^ 24
    a = a *% 7 +% acc[0]
    acc[1] = a ^ 25
    a = a *% 3 +% acc[1]
    acc[2] = a ^ 26
    a = a *% 4 +% acc[2]
    acc[3] = a ^ 27
    a = a *% 5 +% acc[3]
    acc[0] = a ^ 28
    a = a *% 6 +% acc[0]
    acc[1] = a ^ 29
    a = a *% 7 +% acc[1]
    acc[2] = a ^ 30
    a = a *% 3 +% acc[2]
    acc[3] = a ^ 31
    a = a *% 4 +% acc[3]
    acc[0] = a ^ 32
    a = a *% 5 +% acc[0]
    acc[1] = a ^ 33
    a = a *% 6 +% acc[1]
    acc[2] = a ^ 34
    a = a *% 7 +% acc[2]
    acc[3] = a ^ 35
    a = a *% 3 +% acc[3]
    acc[0] = a ^ 36
    a = a *% 4 +% acc[0]
    acc[1] = a ^ 37
    a = a *% 5 +% acc[1]
    acc[2] = a ^ 38
    a = a *% 6 +% acc[2]
    acc[3] = a ^ 39
    a = a *% 7 +% acc[3]
    acc[0] = a ^ 40
    a
}

fn head(x: u32) -> u32 {
    var a = x
    a = a *% 3 +% acc[0]
    acc[1] = a ^ 1
    a = a *% 4 +% acc[1]
    acc[2] = a ^ 2
    a = a *% 5 +% acc[2]
    acc[3] = a ^ 3
    a = a *% 6 +% acc[3]
    acc[0] = a ^ 4
    a = a *% 7 +% acc[0]
    acc[1] = a ^ 5
    a = a *% 3 +% acc[1]
    acc[2] = a ^ 6
    a = a *% 4 +% acc[2]
    acc[3] = a ^ 7
    a = a *% 5 +% acc[3]
    acc[0] = a ^ 8
    a = a *% 6 +% acc[0]
    acc[1] = a ^ 9
    a = a *% 7 +% acc[1]
    acc[2] = a ^ 10
    a = a *% 3 +% acc[2]
    acc[3] = a ^ 11
    a = a *% 4 +% acc[3]
    acc[0] = a ^ 12
    a = a *% 5 +% acc[0]
    acc[1] = a ^ 13
    a = a *% 6 +% acc[1]
    acc[2] = a ^ 14
    a = a *% 7 +% acc[2]
    acc[3] = a ^ 15
    a = a *% 3 +% acc[3]
    acc[0] = a ^ 16
    a = a *% 4 +% acc[0]
    acc[1] = a ^ 17
    a = a *% 5 +% acc[1]
    acc[2] = a ^ 18
    a = a *% 6 +% acc[2]
    acc[3] = a ^ 19
    a = a *% 7 +% acc[3]
    acc[0] = a ^ 20
    a = a *% 3 +% acc[0]
    acc[1] = a ^ 21
    a = a *% 4 +% acc[1]
    acc[2] = a ^ 22
    a = a *% 5 +% acc[2]
    acc[3] = a ^ 23
    a = a *% 6 +% acc[3]
    acc[0] = a ^ 24
    a = a *% 7 +% acc[0]
    acc[1] = a ^ 25
    a = a *% 3 +% acc[1]
    acc[2] = a ^ 26
    a = a *% 4 +% acc[2]
    acc[3] = a ^ 27
    a = a *% 5 +% acc[3]
    acc[0] = a ^ 28
    a = a *% 6 +% acc[0]
    acc[1] = a ^ 29
    a = a *% 7 +% acc[1]
    acc[2] = a ^ 30
    a = a *% 3 +% acc[2]
    acc[3] = a ^ 31
    a = a *% 4 +% acc[3]
    acc[0] = a ^ 32
    a = a *% 5 +% acc[0]
    acc[1] = a ^ 33
    a = a *% 6 +% acc[1]
    acc[2] = a ^ 34
    a = a *% 7 +% acc[2]
    acc[3] = a ^ 35
    a = a *% 3 +% acc[3]
    acc[0] = a ^ 36
    a = a *% 4 +% acc[0]
    acc[1] = a ^ 37
    a = a *% 5 +% acc[1]
    acc[2] = a ^ 38
    a = a *% 6 +% acc[2]
    acc[3] = a ^ 39
    a = a *% 7 +% acc[3]
    acc[0] = a ^ 40
    tail(a)
}

fn main() -> never {
    loop { acc[0] = head(acc[1]) }
}
