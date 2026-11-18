// mote: ir --after flatten
// stage flatten (docs/passes.md §9.1): into an async function a callee is
// small up to OPT_INLINE_FLAT (24), into a plain one up to 5. `step`, a
// large plain function (cost over OPT_INLINE_ONCE_BIG, 300) called once,
// is copied into main; its two calls of `mix` (cost 7) came with its body
// and are still a plain function's calls: they stay calls, where main's
// own call of mix is copied.
static var acc: [u32; 4] = [1, 2, 3, 4]

fn mix(x: u32) -> u32 { ((x *% 3) ^ (x >> 2)) +% (x << 5) ^ 7 }

fn step(x: u32) -> u32 {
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
    a = a *% 3 +% acc[0]
    acc[1] = a ^ 41
    a = a *% 4 +% acc[1]
    acc[2] = a ^ 42
    a = a *% 5 +% acc[2]
    acc[3] = a ^ 43
    a = a *% 6 +% acc[3]
    acc[0] = a ^ 44
    mix(a) +% mix(a +% 1)
}

async fn main() {
    acc[0] = step(acc[1])
    acc[2] = mix(acc[3])
}
