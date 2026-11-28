// mote: size --host windows-x86_64
// A Windows image imports each C function from a DLL it names
// (docs/windows.md §2.1): with more than one in [c] shared, a function
// without #[link] is refused, and so is a #[link] naming a library [c]
// shared does not; a short name the manifest's LIBS lacks is [c] shared's
// own error (err_win_names).
extern "C" fn strlen(s: &u8) -> usize

#[link("gdi32")]
extern "C" fn GetStockObject(i: i32) -> usize

fn main() -> u8 {
    let s: [u8; 1] = [0]
    if strlen(&s[0]) == 0 && GetStockObject(0) != 0 { 0 } else { 1 }
}
