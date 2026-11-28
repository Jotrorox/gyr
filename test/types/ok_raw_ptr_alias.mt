// mote: check
// A type alias may name a raw pointer or a C function type with one, as
// bindgen writes them (`type VkInstance = *mut VkInstance_T`, docs/cabi.md
// §2): the rule applies where the alias is used, here in C's places.
pub struct Handle_T c {}
pub type Handle = *mut Handle_T
pub type Callback = fn(*mut u8, u32) -> u32
pub struct Holder c {
    h: Handle,
}
extern "C" {
    fn create(out: *mut Handle) -> i32
    fn each(h: Handle, cb: Callback)
}
fn main() {}
