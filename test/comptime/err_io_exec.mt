// mote: check
// io.exec is parsed but refused in Phase 1, wherever it appears, even in
// code that never runs; the read functions take a path string.
fn tool() -> [u8] {
    // error@+1: io.exec is refused in Phase 1: comptime code may read files but not run programs
    io.exec("date")
}

// error@+1: io has no function 'write'; it has read, read_bytes and read_csv
const W: [u8] = io.write("x")
// error@+1: io.read_bytes takes a path as a string, found bool
const P: [u8] = io.read_bytes(true)
