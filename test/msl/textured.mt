// mote: check --shaders --host macos-aarch64
// The Metal Shading Language the Metal engine writes of this shader
// (docs/gpu.md §10.2), macOS's default engine; test/msl/fixtures.txt
// records the OS's compiler accepting it (test/msl/fixture.sh).
// A vertex and a fragment stage: a matrix uniform (a [simd<f32, 4>; 4] in
// the gpu struct, which Lane Mote reads as mat<f32, 4, 4>), mat * vector,
// swizzles, two varyings with their locations, a sampled texture, and the
// vector intrinsics dot, cross, normalize, length and mix
// (docs/shader.md §3.4, §7.4, §7.5).

use gpu

struct Camera gpu { mvp: [simd<f32, 4>; 4], light: simd<f32, 4> }
struct Vertex gpu { pos: simd<f32, 4>, normal: simd<f32, 4>, uv: simd<f32, 2> }

shader textured {
    uniform camera: Camera
    storage verts: &[Vertex]
    texture albedo: texture<u8x4>
    sampler smooth

    vertex place(id: u32, v: u32) -> Position {
        let vx = verts[v]
        let n = normalize(vx.normal.xyz)
        let l = normalize(camera.light.xyz)
        let shade = max(dot(n, l), 0.0)
        let side = cross(n, l)
        Position { clip: camera.mvp * vx.pos, @uv: vx.uv, @light: simd(shade, length(side)) }
    }

    fragment paint(uv: simd<f32, 2>, light: simd<f32, 2>, pixel: simd<f32, 4>) -> simd<f32, 4> {
        let c = sample(albedo, smooth, uv)
        let lit = mix(c.rgb * 0.2, c.rgb, light.x)
        if pixel.x < 1.0 {
            return simd(1.0, 0.0, 0.0, 1.0)
        }
        simd(lit, c.a)
    }
}

fn main() -> u8 {
    var dev = match gpu.open_compute() {
        Ok(d) => d,
        Err(_) => return 1,
    }
    var sh = textured.load(&mut dev)
    let _ = sh
    dev.close()
    0
}
