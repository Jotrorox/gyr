// mote: build --lib --target rp2040 -o libx.a
// A core block is started by the image's startup (docs/export.md §2).
static var count: u32 = 0

core 1 {
    loop {
        count = count +% 1
    }
}

pub extern "C" fn mote_count() -> u32 { count }
