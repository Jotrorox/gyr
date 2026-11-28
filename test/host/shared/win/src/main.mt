// mote: size --host windows-x86_64
// C functions of two DLLs in a Windows image (docs/windows.md §2.1, §2.2):
// each import in its DLL's descriptor of the import table, beside the
// runtime's kernel32 calls; the #[c_callback] fn qsort calls has a Win64
// thunk with its unwind record. test/windows/cimport runs such calls.
#[link("ucrt")]
extern "C" {
    fn strlen(s: &u8) -> usize
    fn qsort(base: &mut u32, n: usize, size: usize, cmp: fn(&u32, &u32) -> i32)
}

#[link("user32")]
extern "C" fn CharUpperBuffA(s: &mut u8, n: u32) -> u32

#[c_callback]
fn up(a: &u32, b: &u32) -> i32 {
    let x: u32 = a
    let y: u32 = b
    if x < y { -1 } else if x > y { 1 } else { 0 }
}

fn main() -> u8 {
    var s: [u8; 3] = [0x61, 0x62, 0]
    var a: [u32; 3] = [3, 1, 2]
    qsort(&mut a[0], 3, 4, up)
    let n = CharUpperBuffA(&mut s[0], 2)
    if strlen(&s[0]) == 2 && n == 2 && a[0] == 1 { 0 } else { 1 }
}
