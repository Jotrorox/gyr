// mote: check --std ../../../std
// use c.NAME on the ESP32-C3 (docs/bindgen.md §5): the header's constant
// is there to name (its function too, which nothing links here, so it is
// not called).
use c.tiny

fn main() -> never {
    let m: i32 = tiny.TINY_MAGIC
    assert(m != 0)
    loop {}
}
