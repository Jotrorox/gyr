// mote: check --shaders --host macos-aarch64
// The Metal Shading Language the Metal engine writes of this shader
// (docs/gpu.md §10.2), macOS's default engine; test/msl/fixtures.txt
// records the OS's compiler accepting it (test/msl/fixture.sh).
// atomic_add into a storage buffer, barrier at the top of the body, the
// compute stage's three built-in inputs, integer arithmetic (wrapping on a
// lane), bit operations and shifts, subgroup_sum, break and continue in a
// for (docs/shader.md §7.5).

use gpu

struct Bin gpu { count: u32, total: i32 }
struct Setup gpu { shift: u32, mask: u32 }

shader histogram {
    uniform setup: Setup
    storage values: &[u32]
    storage bins: [Bin]
    storage sums: [f32]

    compute count(id: u32, local_id: u32, workgroup_id: u32) workgroup 64 {
        let v = values[id]
        let b = (v >> setup.shift) & setup.mask
        let old = atomic_add(bins[b].count, 1)
        atomic_add(bins[b].total, (v ^ 0xFF) as i32 - 1)
        barrier()
        var n: u32 = 0
        for i in 0..8 {
            if i == 2 {
                continue
            }
            if (old >> i) % 2 == 1 {
                n = n * 3 + (~(i as u32) & 7)
            }
            if n > 1000 {
                break
            }
        }
        let s = subgroup_sum(n as f32)
        if local_id == 0 && workgroup_id < sums.len() {
            sums[workgroup_id] = s + (old << 1) as f32
        }
    }
}

fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    var sh = histogram.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
