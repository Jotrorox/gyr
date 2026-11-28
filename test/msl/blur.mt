// mote: check --shaders --host macos-aarch64
// The Metal Shading Language the Metal engine writes of this shader
// (docs/gpu.md §10.2), macOS's default engine; test/msl/fixtures.txt
// records the OS's compiler accepting it (test/msl/fixture.sh).
// A compute stage over two storage buffers, one read-only, with push
// constants: a bounded for over a uniform range, a lane-local array, if
// and else, a match, conversions with `as`, min, max and clamp, and integer
// literals typed by what they meet (docs/shader.md §7).

use gpu

struct Params gpu { width: u32, radius: i32, gain: f32 }

shader blur {
    push params: Params
    storage src: &[f32]
    storage dst: [f32]

    compute run(id: u32) workgroup 128 {
        if id >= src.len() {
            return
        }
        let x = id as i32
        var sum = 0.0
        var weights = [1.0, 2.0, 1.0]
        for k in -params.radius..params.radius + 1 {
            let j = clamp(x + k, 0, params.width as i32 - 1)
            var w = 1.0
            match k {
                -1 | 1 => w = weights[0],
                0 => w = weights[1],
                _ => {
                    w = 0.5
                },
            }
            sum += src[j as u32] * w
        }
        weights[2] = sum
        if sum > 100.0 {
            dst[id] = min(sum * params.gain, 255.0)
        } else if sum < 0.0 {
            dst[id] = 0.0
        } else {
            dst[id] = max(sum, 1.0) / 2
        }
    }
}

fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    var sh = blur.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
