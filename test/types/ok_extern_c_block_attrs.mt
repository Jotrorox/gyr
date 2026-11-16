// mote: check
// An extern block's attributes are each function's (docs/cabi.md §1, §7):
// the block's #[stack_bound] holds for both, and a function's own comes
// after it. A function of the block may be pub; a single declaration may
// stand outside a block.
#[stack_bound(512)]
extern "C" {
    pub fn open(path: &[u8], flags: u32) -> i32
    #[stack_bound(64)]
    fn close(fd: i32) -> i32
}
extern "C" fn sync()
fn reopen(p: &[u8]) -> i32 {
    sync()
    close(open(p, 0))
}
