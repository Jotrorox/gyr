// mote: check --host macos-aarch64
// A growing array's elements are sized (docs/stacks.md §2): [[u8]; >..]
// once type-checked and built, and its pushes and reads were garbage (Phase 4
// task 71's strlist port). A sequential array of a variable-mode enum is the
// sized form of variable-size elements (docs/enums.md).
fn main() {
    var text: [u8; >..] = "ab cdef g"
    var words: [[u8]; >..] = [] // error@+0: 'words' holds [u8], whose size is not fixed: a growing array's elements are sized (docs/stacks.md §2)
    words.push(text[0..2])
}
