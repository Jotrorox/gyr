// mote: ir --after flatten
// stage flatten (docs/passes.md §9.1): into an async function a callee is
// small up to OPT_INLINE_FLAT (24), into a plain one up to 5. `step`, a
// plain function called once, is copied into main; the two calls of `mix`
// (cost 7) that came with its body are still a plain function's calls and
// stay calls, where main's own call of mix is copied.
static var acc: u32 = 0

fn mix(x: u32) -> u32 { ((x *% 3) ^ (x >> 2)) +% (x << 5) ^ 7 }

fn step(x: u32) -> u32 { mix(x) +% mix(x +% 1) }

async fn main() {
    acc = step(acc)
    acc = mix(acc)
}
