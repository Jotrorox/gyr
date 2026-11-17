// mote: check
// A module that exports to C and declares a C function, for the name
// checks of docs/export.md §1 (err_export_c_twice, err_export_c_extern).
pub extern "C" fn mote_sum(a: u32, b: u32) -> u32 {
    a +% b
}

extern "C" {
    pub fn c_version() -> u32
}
