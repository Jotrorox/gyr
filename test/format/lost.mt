// mote: fmt -o -
// A comment where the printer has no line break to keep (after a `.` that
// continues the line) is not dropped: mote fmt leaves the file as it is
// and says where the comment is (docs/tools.md §4).
struct P { x: u8 }

fn get(p: P) -> u8 {
    p. // error@+0: mote fmt has no place for this comment (1 in all); the file is left as it is: put the comment on a line of its own
        x
}
